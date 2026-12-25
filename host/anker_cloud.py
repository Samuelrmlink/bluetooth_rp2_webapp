"""Optional Anker Solix cloud sign-in & local P-256 key generation helpers.

Pure Python 3.12 stdlib only (no third-party packages) so this module runs
identically on desktop Python and Android Chaquopy.

Security contract:
- Never persists email, password, auth_token, or gtoken to disk or memory cache.
- Never returns auth_token or gtoken to callers.
- Never bypasses or retries CAPTCHA (100032) or MFA/verification (26052).
- Strictly validates HTTPS certificates using ssl.create_default_context().
"""

import base64
import hashlib
import json
import re
import secrets
import ssl
import time
import urllib.error
import urllib.request
import uuid
from urllib.parse import urlparse

# --- NIST P-256 (secp256r1 / prime256v1) ---------------------------------

P256_P = 0xFFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF
P256_A = P256_P - 3
P256_B = 0x5AC635D8AA3A93E7B3EBBD55769886BC651D06B0CC53B0F63BCE3C3E27D2604B
P256_N = 0xFFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551
P256_GX = 0x6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296
P256_GY = 0x4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5
P256_G = (P256_GX, P256_GY)

# Static Anker/Eufy cloud ECDH public key (uncompressed secp256r1, 65 bytes).
SERVER_PUBLIC_KEY = (
    "04c5c00c4f8d1197cc7c3167c52bf7acb054d722f0ef08dcd7e0883236e0d72a38"
    "68d9750cb47fa4619248f3d83f0f662671dadc6e2d31c2f41db0161651c7c076"
)

REGION_BASE_URLS = {
    "US": "https://ankerpower-api.anker.com",
    "EU": "https://ankerpower-api-eu.anker.com",
}

EU_COUNTRIES = frozenset({
    "AT", "BE", "BG", "CH", "CY", "CZ", "DE", "DK", "EE", "ES", "FI", "FR",
    "GB", "GR", "HR", "HU", "IE", "IS", "IT", "LI", "LT", "LU", "LV", "MT",
    "NL", "NO", "PL", "PT", "RO", "SE", "SI", "SK", "UK",
})

_HEX64_RE = re.compile(r"^[0-9a-fA-F]{64}$")
_HEX12_RE = re.compile(r"^[0-9a-fA-F]{12}$")
_COUNTRY_RE = re.compile(r"^[A-Za-z]{2}$")
_ANKER_HOST_RE = re.compile(r"^[a-z0-9-]+(?:\.[a-z0-9-]+)*\.anker\.com$")

# --- Pure-Python P-256 arithmetic (Jacobian coordinates) -----------------


def p256_is_on_curve(x, y):
    if not (0 <= x < P256_P and 0 <= y < P256_P):
        return False
    return (y * y - (x * x * x + P256_A * x + P256_B)) % P256_P == 0


def _jac_double(pt):
    x1, y1, z1 = pt
    if z1 == 0 or y1 == 0:
        return (0, 1, 0)
    p = P256_P
    delta = (z1 * z1) % p
    gamma = (y1 * y1) % p
    beta = (x1 * gamma) % p
    alpha = (3 * (x1 - delta) * (x1 + delta)) % p
    x3 = (alpha * alpha - 8 * beta) % p
    z3 = ((y1 + z1) * (y1 + z1) - gamma - delta) % p
    y3 = (alpha * (4 * beta - x3) - 8 * gamma * gamma) % p
    return (x3, y3, z3)


def _jac_add(pt1, pt2):
    x1, y1, z1 = pt1
    x2, y2, z2 = pt2
    if z1 == 0:
        return pt2
    if z2 == 0:
        return pt1
    p = P256_P
    z1z1 = (z1 * z1) % p
    z2z2 = (z2 * z2) % p
    u1 = (x1 * z2z2) % p
    u2 = (x2 * z1z1) % p
    s1 = (y1 * z2 * z2z2) % p
    s2 = (y2 * z1 * z1z1) % p
    h = (u2 - u1) % p
    r = (s2 - s1) % p
    if h == 0:
        if r == 0:
            return _jac_double(pt1)
        return (0, 1, 0)
    hh = (h * h) % p
    hhh = (h * hh) % p
    v = (u1 * hh) % p
    x3 = (r * r - hhh - 2 * v) % p
    y3 = (r * (v - x3) - s1 * hhh) % p
    z3 = (h * z1 * z2) % p
    return (x3, y3, z3)


def _jac_to_affine(pt):
    x, y, z = pt
    if z == 0:
        return None
    p = P256_P
    z_inv = pow(z, p - 2, p)
    z_inv2 = (z_inv * z_inv) % p
    z_inv3 = (z_inv2 * z_inv) % p
    return ((x * z_inv2) % p, (y * z_inv3) % p)


def p256_scalar_mul(scalar, point=P256_G):
    """Multiply a P-256 affine point by 1 <= scalar < P256_N."""
    if not (1 <= scalar < P256_N):
        raise ValueError("P-256 scalar out of range")
    px, py = point
    if not p256_is_on_curve(px, py):
        raise ValueError("point is not on secp256r1")
    r0 = (0, 1, 0)
    r1 = (px, py, 1)
    for bit in range(255, -1, -1):
        if (scalar >> bit) & 1:
            r0 = _jac_add(r0, r1)
            r1 = _jac_double(r1)
        else:
            r1 = _jac_add(r0, r1)
            r0 = _jac_double(r0)
    out = _jac_to_affine(r0)
    if out is None:
        raise ValueError("point at infinity")
    return out


def p256_decode_public_key(pub_hex):
    """Decode a 65-byte uncompressed SEC1 public key hex string to (x, y)."""
    raw = bytes.fromhex(pub_hex)
    if len(raw) != 65 or raw[0] != 0x04:
        raise ValueError("expected 65-byte uncompressed SEC1 public key")
    x = int.from_bytes(raw[1:33], "big")
    y = int.from_bytes(raw[33:65], "big")
    if not p256_is_on_curve(x, y):
        raise ValueError("public key point is not on secp256r1")
    return (x, y)


def p256_encode_public_key(point):
    """Encode an affine P-256 point as 130 lowercase hex chars (04 || x || y)."""
    x, y = point
    return (b"\x04" + x.to_bytes(32, "big") + y.to_bytes(32, "big")).hex()


def p256_public_key_hex(priv_int):
    """Compute uncompressed SEC1 public key hex from scalar 1 <= d < P256_N."""
    return p256_encode_public_key(p256_scalar_mul(priv_int, P256_G))


def p256_ecdh(priv_int, peer_pub_hex):
    """Return 32-byte ECDH shared secret (x-coordinate of d * Q_peer)."""
    peer_pt = p256_decode_public_key(peer_pub_hex)
    shared_x, _shared_y = p256_scalar_mul(priv_int, peer_pt)
    return shared_x.to_bytes(32, "big")


# --- Pure-Python AES-256-CBC with PKCS#7 padding (FIPS-197) --------------

_AES_SBOX = (
    0x63, 0x7C, 0x77, 0x7B, 0xF2, 0x6B, 0x6F, 0xC5, 0x30, 0x01, 0x67, 0x2B, 0xFE, 0xD7, 0xAB, 0x76,
    0xCA, 0x82, 0xC9, 0x7D, 0xFA, 0x59, 0x47, 0xF0, 0xAD, 0xD4, 0xA2, 0xAF, 0x9C, 0xA4, 0x72, 0xC0,
    0xB7, 0xFD, 0x93, 0x26, 0x36, 0x3F, 0xF7, 0xCC, 0x34, 0xA5, 0xE5, 0xF1, 0x71, 0xD8, 0x31, 0x15,
    0x04, 0xC7, 0x23, 0xC3, 0x18, 0x96, 0x05, 0x9A, 0x07, 0x12, 0x80, 0xE2, 0xEB, 0x27, 0xB2, 0x75,
    0x09, 0x83, 0x2C, 0x1A, 0x1B, 0x6E, 0x5A, 0xA0, 0x52, 0x3B, 0xD6, 0xB3, 0x29, 0xE3, 0x2F, 0x84,
    0x53, 0xD1, 0x00, 0xED, 0x20, 0xFC, 0xB1, 0x5B, 0x6A, 0xCB, 0xBE, 0x39, 0x4A, 0x4C, 0x58, 0xCF,
    0xD0, 0xEF, 0xAA, 0xFB, 0x43, 0x4D, 0x33, 0x85, 0x45, 0xF9, 0x02, 0x7F, 0x50, 0x3C, 0x9F, 0xA8,
    0x51, 0xA3, 0x40, 0x8F, 0x92, 0x9D, 0x38, 0xF5, 0xBC, 0xB6, 0xDA, 0x21, 0x10, 0xFF, 0xF3, 0xD2,
    0xCD, 0x0C, 0x13, 0xEC, 0x5F, 0x97, 0x44, 0x17, 0xC4, 0xA7, 0x7E, 0x3D, 0x64, 0x5D, 0x19, 0x73,
    0x60, 0x81, 0x4F, 0xDC, 0x22, 0x2A, 0x90, 0x88, 0x46, 0xEE, 0xB8, 0x14, 0xDE, 0x5E, 0x0B, 0xDB,
    0xE0, 0x32, 0x3A, 0x0A, 0x49, 0x06, 0x24, 0x5C, 0xC2, 0xD3, 0xAC, 0x62, 0x91, 0x95, 0xE4, 0x79,
    0xE7, 0xC8, 0x37, 0x6D, 0x8D, 0xD5, 0x4E, 0xA9, 0x6C, 0x56, 0xF4, 0xEA, 0x65, 0x7A, 0xAE, 0x08,
    0xBA, 0x78, 0x25, 0x2E, 0x1C, 0xA6, 0xB4, 0xC6, 0xE8, 0xDD, 0x74, 0x1F, 0x4B, 0xBD, 0x8B, 0x8A,
    0x70, 0x3E, 0xB5, 0x66, 0x48, 0x03, 0xF6, 0x0E, 0x61, 0x35, 0x57, 0xB9, 0x86, 0xC1, 0x1D, 0x9E,
    0xE1, 0xF8, 0x98, 0x11, 0x69, 0xD9, 0x8E, 0x94, 0x9B, 0x1E, 0x87, 0xE9, 0xCE, 0x55, 0x28, 0xDF,
    0x8C, 0xA1, 0x89, 0x0D, 0xBF, 0xE6, 0x42, 0x68, 0x41, 0x99, 0x2D, 0x0F, 0xB0, 0x54, 0xBB, 0x16,
)

_AES_RCON = (0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40)


def _xtime(b):
    return ((b << 1) ^ 0x1B) & 0xFF if (b & 0x80) else (b << 1)


def _aes256_expand_key(key):
    if len(key) != 32:
        raise ValueError("AES-256 requires a 32-byte key")
    sbox = _AES_SBOX
    w = [list(key[i:i + 4]) for i in range(0, 32, 4)]
    for i in range(8, 60):
        t = w[i - 1][:]
        if i % 8 == 0:
            t = [sbox[t[1]] ^ _AES_RCON[(i // 8) - 1], sbox[t[2]], sbox[t[3]], sbox[t[0]]]
        elif i % 8 == 4:
            t = [sbox[b] for b in t]
        prev = w[i - 8]
        w.append([prev[0] ^ t[0], prev[1] ^ t[1], prev[2] ^ t[2], prev[3] ^ t[3]])
    rkeys = []
    for r in range(15):
        rk = []
        for c in range(4):
            rk.extend(w[r * 4 + c])
        rkeys.append(rk)
    return rkeys


def aes256_encrypt_block(key, block):
    """Encrypt one 16-byte block with AES-256 (FIPS-197)."""
    if len(block) != 16:
        raise ValueError("AES block must be 16 bytes")
    rkeys = _aes256_expand_key(key)
    return bytes(_aes256_encrypt_block_expanded(rkeys, block))


def _aes256_encrypt_block_expanded(rkeys, block):
    sbox = _AES_SBOX
    rk0 = rkeys[0]
    s = [block[i] ^ rk0[i] for i in range(16)]
    for r in range(1, 14):
        # SubBytes + ShiftRows
        t = [
            sbox[s[0]],  sbox[s[5]],  sbox[s[10]], sbox[s[15]],
            sbox[s[4]],  sbox[s[9]],  sbox[s[14]], sbox[s[3]],
            sbox[s[8]],  sbox[s[13]], sbox[s[2]],  sbox[s[7]],
            sbox[s[12]], sbox[s[1]],  sbox[s[6]],  sbox[s[11]],
        ]
        # MixColumns + AddRoundKey
        rk = rkeys[r]
        for c in range(0, 16, 4):
            a0, a1, a2, a3 = t[c], t[c + 1], t[c + 2], t[c + 3]
            xr = a0 ^ a1 ^ a2 ^ a3
            s[c]     = a0 ^ xr ^ _xtime(a0 ^ a1) ^ rk[c]
            s[c + 1] = a1 ^ xr ^ _xtime(a1 ^ a2) ^ rk[c + 1]
            s[c + 2] = a2 ^ xr ^ _xtime(a2 ^ a3) ^ rk[c + 2]
            s[c + 3] = a3 ^ xr ^ _xtime(a3 ^ a0) ^ rk[c + 3]
    # Final round: SubBytes + ShiftRows + AddRoundKey
    rk14 = rkeys[14]
    return [
        sbox[s[0]]  ^ rk14[0],  sbox[s[5]]  ^ rk14[1],  sbox[s[10]] ^ rk14[2],  sbox[s[15]] ^ rk14[3],
        sbox[s[4]]  ^ rk14[4],  sbox[s[9]]  ^ rk14[5],  sbox[s[14]] ^ rk14[6],  sbox[s[3]]  ^ rk14[7],
        sbox[s[8]]  ^ rk14[8],  sbox[s[13]] ^ rk14[9],  sbox[s[2]]  ^ rk14[10], sbox[s[7]]  ^ rk14[11],
        sbox[s[12]] ^ rk14[12], sbox[s[1]]  ^ rk14[13], sbox[s[6]]  ^ rk14[14], sbox[s[11]] ^ rk14[15],
    ]


def pkcs7_pad(data, block_size=16):
    pad_len = block_size - (len(data) % block_size)
    return data + bytes([pad_len]) * pad_len


def aes256_cbc_encrypt(key, iv, plaintext, *, pad=True):
    """Encrypt bytes with AES-256-CBC (PKCS#7 padding enabled by default)."""
    if len(key) != 32:
        raise ValueError("AES-256 key must be 32 bytes")
    if len(iv) != 16:
        raise ValueError("AES-CBC IV must be 16 bytes")
    data = pkcs7_pad(plaintext, 16) if pad else plaintext
    if len(data) == 0 or (len(data) % 16) != 0:
        raise ValueError("unpadded plaintext must be a non-empty multiple of 16 bytes")
    rkeys = _aes256_expand_key(key)
    prev = list(iv)
    out = bytearray()
    for off in range(0, len(data), 16):
        xored = [data[off + i] ^ prev[i] for i in range(16)]
        prev = _aes256_encrypt_block_expanded(rkeys, xored)
        out.extend(prev)
    return bytes(out)


# --- Local Key & Guest ID Helpers ----------------------------------------


def is_valid_private_key_hex(value):
    """True if value is a 64-hex-char P-256 scalar in [1, P256_N - 1]."""
    if not isinstance(value, str) or not _HEX64_RE.match(value):
        return False
    d = int(value, 16)
    return 1 <= d < P256_N


def generate_local_private_key():
    """Generate a random 32-byte P-256 private scalar as 64 lowercase hex chars."""
    while True:
        raw = secrets.token_bytes(32)
        d = int.from_bytes(raw, "big")
        if 1 <= d < P256_N:
            return raw.hex()


def generate_guest_user_id():
    """Generate a local guest UUIDv4 string (no Anker cloud account needed)."""
    return str(uuid.uuid4())


# --- Anker Solix Cloud Login & Bound Device Discovery --------------------


def resolve_region(country="US", region=None):
    """Return (region_code, base_url, country_upper)."""
    c = (country or "US").strip().upper()
    if not _COUNTRY_RE.match(c):
        c = "US"
    if region:
        r = str(region).strip().upper()
        if r in REGION_BASE_URLS:
            return r, REGION_BASE_URLS[r], c
    r = "EU" if c in EU_COUNTRIES else "US"
    return r, REGION_BASE_URLS[r], c


def format_gmt_offset(tz_offset_sec=0):
    """Format UTC offset in seconds as 'GMT+HH:MM' / 'GMT-HH:MM'."""
    sec = int(tz_offset_sec or 0)
    sign = "+" if sec >= 0 else "-"
    sec = abs(sec)
    hours, rem = divmod(sec, 3600)
    minutes = rem // 60
    return f"GMT{sign}{hours:02d}:{minutes:02d}"


def compute_gtoken(user_id):
    """Anker gtoken header: lowercase hex MD5 of UTF-8 user_id."""
    return hashlib.md5(str(user_id).encode("utf-8")).hexdigest()


def encrypt_login_password(password, *, priv_int=None, server_pub_hex=SERVER_PUBLIC_KEY):
    """Encrypt login password using Anker's P-256 ECDH + AES-256-CBC-PKCS7 scheme.

    Returns (client_public_key_hex, base64_encrypted_password).
    """
    if priv_int is None:
        priv_int = int(generate_local_private_key(), 16)
    client_pub_hex = p256_public_key_hex(priv_int)
    shared = p256_ecdh(priv_int, server_pub_hex)
    ciphertext = aes256_cbc_encrypt(shared, shared[:16], password.encode("utf-8"), pad=True)
    return client_pub_hex, base64.b64encode(ciphertext).decode("ascii")


def _safe_anker_base_url(domain):
    """Validate server-indicated domain to prevent SSRF; must be *.anker.com."""
    if not isinstance(domain, str):
        return None
    host = domain.strip().lower()
    if host.startswith("https://"):
        host = urlparse(host).hostname or ""
    elif "://" in host or "/" in host or ":" in host:
        return None
    if not _ANKER_HOST_RE.match(host):
        return None
    return f"https://{host}"


def _format_ble_mac(raw):
    if not isinstance(raw, str):
        return ""
    s = raw.strip().upper()
    if _HEX12_RE.match(s):
        return ":".join(s[i:i + 2] for i in range(0, 12, 2))
    return s


def _sanitize_devices(payload):
    """Extract sanitized [{name, sku, sn, mac}] from get_relate_and_bind_devices."""
    data = payload.get("data") if isinstance(payload, dict) else None
    if isinstance(data, dict):
        items = data.get("data")
        if not isinstance(items, list):
            items = data.get("devices") if isinstance(data.get("devices"), list) else []
    elif isinstance(data, list):
        items = data
    else:
        items = []
    out = []
    seen = set()
    for item in items:
        if not isinstance(item, dict):
            continue
        sn = str(item.get("device_sn") or "").strip()
        mac = _format_ble_mac(item.get("bt_ble_mac") or item.get("bt_ble_id") or "")
        sku = str(item.get("device_pn") or item.get("device_model") or "").strip()
        name = str(item.get("device_name") or item.get("name") or sku or sn).strip()
        if not (sn or mac or name):
            continue
        key = (sn, mac)
        if key in seen:
            continue
        seen.add(key)
        out.append({
            "name": name,
            "sku": sku,
            "sn": sn,
            "mac": mac,
        })
    return out


def _post_json(url, payload, headers, timeout=15.0):
    parsed = urlparse(url)
    if parsed.scheme != "https" or not parsed.hostname or not _ANKER_HOST_RE.match(parsed.hostname.lower()):
        raise ValueError(f"refused non-Anker HTTPS URL: {url}")
    body = json.dumps(payload, separators=(",", ":")).encode("utf-8")
    req = urllib.request.Request(url, data=body, headers=headers, method="POST")
    ctx = ssl.create_default_context()
    with urllib.request.urlopen(req, timeout=timeout, context=ctx) as resp:
        raw = resp.read(2 * 1024 * 1024)
    return json.loads(raw.decode("utf-8"))


def _classify_login_error(code, msg, data):
    msg_s = str(msg or "").strip()
    msg_l = msg_s.lower()
    if code == 100032 or "captcha" in msg_l or (isinstance(data, dict) and data.get("captcha_id")):
        return {
            "ok": False,
            "code": "captcha",
            "anker_code": int(code) if isinstance(code, int) else 100032,
            "message": (
                "Anker requested a CAPTCHA verification challenge. "
                "Automatic sign-in cannot proceed — wait 15–30 minutes, sign in via the Anker app, "
                "or use Guest / Local Pairing instead."
            ),
        }
    if (
        code in (26052, 26053)
        or (isinstance(data, dict) and bool(data.get("need_verify_code")))
        or "verify" in msg_l
    ):
        return {
            "ok": False,
            "code": "mfa",
            "anker_code": int(code) if isinstance(code, int) else 26052,
            "message": (
                "Anker requires two-factor / email verification for this account. "
                "Sign-in cannot bypass verification — use Guest / Local Pairing or enter your user_id manually."
            ),
        }
    if code in (26006, 26015, 26050):
        return {
            "ok": False,
            "code": "auth_failed",
            "anker_code": int(code),
            "message": "Invalid Anker email, password, or region.",
        }
    detail = f": {msg_s}" if msg_s else ""
    return {
        "ok": False,
        "code": "anker_error",
        "anker_code": int(code) if isinstance(code, int) else -1,
        "message": f"Anker sign-in failed (code {code}){detail}",
    }


def login_and_discover(
    email,
    password,
    country="US",
    region=None,
    tz_offset_sec=0,
    fetch_devices=True,
    *,
    _post=None,
    timeout=15.0,
):
    """Sign in to Anker Solix cloud to obtain user_id and optionally bound devices.

    Never persists credentials or returns auth_token / gtoken.
    Never bypasses or retries CAPTCHA (100032) or MFA (26052 / need_verify_code).
    """
    email_s = str(email or "").strip()
    if not email_s or not isinstance(password, str) or not password:
        return {
            "ok": False,
            "code": "bad_request",
            "anker_code": 0,
            "message": "Email and password are required.",
        }

    try:
        tz_sec = int(tz_offset_sec or 0)
    except (TypeError, ValueError):
        tz_sec = 0

    resolved_region, base_url, country_upper = resolve_region(country, region)
    post_fn = _post or (lambda url, payload, headers: _post_json(url, payload, headers, timeout=timeout))

    base_headers = {
        "content-type": "application/json",
        "country": country_upper,
        "timezone": format_gmt_offset(tz_sec),
        "model-type": "DESKTOP",
        "app-name": "anker_power",
        "os-type": "android",
    }

    def do_login(target_base):
        client_pub_hex, enc_password = encrypt_login_password(password)
        login_payload = {
            "ab": country_upper,
            "client_secret_info": {
                "public_key": client_pub_hex,
            },
            "enc": 0,
            "email": email_s,
            "password": enc_password,
            "time_zone": tz_sec * 1000,
            "transaction": str(int(time.time() * 1000)),
        }
        return post_fn(f"{target_base}/passport/login", login_payload, dict(base_headers))

    try:
        resp = do_login(base_url)
    except urllib.error.HTTPError as exc:
        return {
            "ok": False,
            "code": "network",
            "anker_code": 0,
            "message": f"Anker server returned HTTP {exc.code}.",
        }
    except (urllib.error.URLError, TimeoutError, OSError, ValueError, json.JSONDecodeError) as exc:
        return {
            "ok": False,
            "code": "network",
            "anker_code": 0,
            "message": f"Could not reach Anker cloud ({exc}).",
        }

    if not isinstance(resp, dict):
        return {
            "ok": False,
            "code": "anker_error",
            "anker_code": -1,
            "message": "Unexpected response from Anker cloud.",
        }

    code = resp.get("code")
    msg = resp.get("msg") or ""
    data = resp.get("data") if isinstance(resp.get("data"), dict) else {}

    if code != 0 or data.get("need_verify_code"):
        return _classify_login_error(code, msg, data)

    # If Anker returned a regional domain hint without an auth_token, follow it once.
    api_base = base_url
    hint_base = _safe_anker_base_url(data.get("domain"))
    if not data.get("auth_token") and hint_base and hint_base != base_url:
        api_base = hint_base
        try:
            resp2 = do_login(api_base)
        except urllib.error.HTTPError as exc:
            return {
                "ok": False,
                "code": "network",
                "anker_code": 0,
                "message": f"Anker regional server returned HTTP {exc.code}.",
            }
        except (urllib.error.URLError, TimeoutError, OSError, ValueError, json.JSONDecodeError) as exc:
            return {
                "ok": False,
                "code": "network",
                "anker_code": 0,
                "message": f"Could not reach Anker regional server ({exc}).",
            }
        if not isinstance(resp2, dict):
            return {
                "ok": False,
                "code": "anker_error",
                "anker_code": -1,
                "message": "Unexpected response from Anker regional server.",
            }
        code = resp2.get("code")
        msg = resp2.get("msg") or ""
        data = resp2.get("data") if isinstance(resp2.get("data"), dict) else {}
        if code != 0 or data.get("need_verify_code"):
            return _classify_login_error(code, msg, data)
    elif hint_base:
        api_base = hint_base

    user_id = str(data.get("user_id") or "").strip()
    auth_token = str(data.get("auth_token") or "").strip()
    ab_code = str(data.get("ab_code") or country_upper).strip().upper()
    if "-eu." in api_base:
        resolved_region = "EU"
    elif "ankerpower-api." in api_base:
        resolved_region = "US"

    if not user_id:
        return {
            "ok": False,
            "code": "anker_error",
            "anker_code": 0,
            "message": "Anker login succeeded but did not return a user_id.",
        }

    devices = []
    warning = None
    if fetch_devices and auth_token:
        auth_headers = dict(base_headers)
        auth_headers["country"] = ab_code if _COUNTRY_RE.match(ab_code) else country_upper
        auth_headers["x-auth-token"] = auth_token
        auth_headers["gtoken"] = compute_gtoken(user_id)
        try:
            dev_resp = post_fn(
                f"{api_base}/power_service/v1/app/get_relate_and_bind_devices",
                {},
                auth_headers,
            )
            if isinstance(dev_resp, dict) and dev_resp.get("code") == 0:
                devices = _sanitize_devices(dev_resp)
            elif isinstance(dev_resp, dict):
                warning = f"Signed in, but device list returned code {dev_resp.get('code')}."
        except Exception as exc:
            warning = f"Signed in, but could not fetch bound devices ({exc})."

    # Never include auth_token, gtoken, email, or password in the returned dict.
    out = {
        "ok": True,
        "user_id": user_id,
        "region": resolved_region,
        "country": ab_code if _COUNTRY_RE.match(ab_code) else country_upper,
        "devices": devices,
    }
    if warning:
        out["warning"] = warning
    return out
