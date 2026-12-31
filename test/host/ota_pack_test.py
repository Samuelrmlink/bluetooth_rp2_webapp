#!/usr/bin/env python3
"""Self-contained host test suite for BTGW-OTA v1 (tools/ota_pack.py & tools/mklfs_host.c).

Tests:
  1. Canonical .ota.tar packing (full & delta FW, delta/full/unchanged/deleted assets,
     configs, PEX raw & delta, zlib co-proc, TBYB policy, staging headroom, tarfile compat).
  2. ECDSA P-256 signing & verification with temporary keypair (ota_pubkey.h + PEM),
     rejection of tampered manifest/member/inner-FW-sig/bad-order/oversized-manifest/orphan/unsigned-FW.
  3. MCUboot .ota.mcuboot.bin wrapping & unwrapping ("ustar" at offset 32+257, TLV tamper reject).
  4. Mode C split into chained stages under tight LittleFS budget + full re-verification.
  5. mklfs_host + RP2350 factory UF2 (non-TBYB guard, Pico 2 W + Fruit Jam layouts,
     pure-Python UF2 decode, LittleFS round-trip mount & SHA-256 check, PEX PXI1 check).
  6. ESP32 merged factory .bin @ 0x0 + flasher_args.json + LittleFS slice round-trip verify.
  7. PC full-tar release caching, diff-tar (FW + assets + binary PEX), byte-for-byte
     reconstruction from v1.0 full tar, cache lookup, and auto-delta deploy payload prep.
"""
from __future__ import annotations

import hashlib
import io
import json
import os
import pathlib
import struct
import subprocess
import sys
import tarfile
import tempfile
import zlib

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
TOOLS_DIR = REPO_ROOT / "tools"
sys.path.insert(0, str(TOOLS_DIR))

import ota_delta  # noqa: E402
import ota_pack  # noqa: E402


def _make_test_keypair(td: pathlib.Path) -> tuple[pathlib.Path, pathlib.Path, pathlib.Path]:
    """Generate a temporary ECDSA P-256 keypair, PEM pubkey, and C ota_pubkey.h."""
    priv = td / "test-ota-key.pem"
    pub_pem = td / "test-ota-pub.pem"
    pub_h = td / "test_ota_pubkey.h"

    subprocess.check_call(
        ["openssl", "ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", str(priv)],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    subprocess.check_call(
        ["openssl", "ec", "-in", str(priv), "-pubout", "-out", str(pub_pem)],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    der = subprocess.check_output(
        ["openssl", "ec", "-in", str(priv), "-pubout", "-outform", "DER"],
        stderr=subprocess.DEVNULL,
    )
    assert len(der) >= 65 and der[-65] == 0x04
    raw64 = der[-64:]
    rows = [
        "    " + ", ".join(f"0x{b:02x}" for b in raw64[i : i + 8]) + ","
        for i in range(0, 64, 8)
    ]
    pub_h.write_text(
        "#ifndef OTA_PUBKEY_H\n#define OTA_PUBKEY_H\n#include <stdint.h>\n"
        "static const uint8_t OTA_PUBKEY[64] = {\n"
        + "\n".join(rows)
        + "\n};\n#endif\n",
        encoding="utf-8",
    )
    return priv, pub_pem, pub_h


def _make_synthetic_rp2350_fw(
    size: int = 32768,
    *,
    major: int = 2,
    minor: int = 0,
    patch: int = 4920,
    tbyb: bool = False,
    seed: int = 17,
) -> bytes:
    """Create a realistic synthetic RP2350 firmware with a valid PICOBIN block."""
    buf = bytearray((i * 31 + seed) & 0xFF for i in range(size))
    img_type = 0x1101 | (0x8000 if tbyb else 0x0000)  # RISC-V exe, optional TBYB bit
    packed_ma = (major << 8) | minor
    ver_word = (packed_ma << 16) | patch
    struct.pack_into(
        "<IIIIIIII",
        buf,
        64,
        ota_pack.PICOBIN_BLOCK_MARKER_START,
        ota_pack.PICOBIN_ITEM_1BS_IMAGE_TYPE | (1 << 8) | (img_type << 16),
        ota_pack.PICOBIN_ITEM_1BS_VERSION | (2 << 8),
        ver_word,
        ota_pack.PICOBIN_ITEM_LAST | (3 << 8),
        0,
        ota_pack.PICOBIN_BLOCK_MARKER_END,
        0,
    )
    return bytes(buf)


def _make_synthetic_pic_pex(name: str, payload_size: int = 2048, target: int = ota_pack.PEX_TARGET_RV32IMAC_C5) -> bytes:
    """Create a valid synthetic PIC/RAM-only .pex binary for PXI1 partition testing."""
    meta = name.encode("ascii") + b"\x00"
    meta_padded = meta + b"\x00" * ((-len(meta)) % 4)
    sec_off = ota_pack.PEX_HEADER_SIZE
    meta_off = sec_off + 12  # 1 section entry
    image_off = meta_off + len(meta_padded)
    text_sz = payload_size
    file_size = image_off + text_sz

    hdr = bytearray(ota_pack.PEX_HEADER_SIZE)
    struct.pack_into(
        "<IHHHHI",
        hdr,
        0,
        ota_pack.PEX_MAGIC,
        1, 0,
        ota_pack.PEX_HEADER_SIZE,
        target,
        file_size,
    )
    struct.pack_into(
        "<IHHIIIIIIIIIIIII",
        hdr,
        16,
        0,                  # features
        1, 0,               # api_major, api_minor
        ota_pack.PEX_F_PIC, # flags
        0x00010002,         # version
        text_sz,            # image_size
        text_sz, 0, 0, 0,   # text, ro, data, bss
        2048, 4,            # stack, entry
        1, sec_off, image_off,
        0,                  # crc
    )
    hdr[76:92] = hashlib.sha256(name.encode()).digest()[:16]
    sec = struct.pack("<HHII", ota_pack.PEX_SEC_META, 0, meta_off, len(meta_padded))
    code = bytes((i * 13 + len(name)) & 0xFF for i in range(text_sz))
    out = bytes(hdr) + sec + meta_padded + code
    assert len(out) == file_size
    return out


_TEST_DEFAULT_CACHE_DIR: str = ""


def _run_cli(
    *args: str,
    expect_ok: bool = True,
    env_override: dict[str, str] | None = None,
) -> subprocess.CompletedProcess[str]:
    env = os.environ.copy()
    if _TEST_DEFAULT_CACHE_DIR and "BTGW_OTA_TAR_CACHE" not in env:
        env["BTGW_OTA_TAR_CACHE"] = _TEST_DEFAULT_CACHE_DIR
    if env_override:
        env.update(env_override)
    proc = subprocess.run(
        [sys.executable, str(TOOLS_DIR / "ota_pack.py"), *args],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        env=env,
    )
    if expect_ok and proc.returncode != 0:
        raise AssertionError(
            f"ota_pack.py {' '.join(args)} failed (rc={proc.returncode}):\n"
            f"STDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )
    if not expect_ok and proc.returncode == 0:
        raise AssertionError(
            f"ota_pack.py {' '.join(args)} unexpectedly succeeded!\nSTDOUT:\n{proc.stdout}"
        )
    return proc


# ---------------------------------------------------------------------------
# Test 1: Canonical .ota.tar packing (full + delta FW, assets delta/full/del,
#         configs, PEX raw/delta, zlib coproc, TBYB policy, tarfile compat)
# ---------------------------------------------------------------------------

def test_canonical_pack_and_verify() -> None:
    with tempfile.TemporaryDirectory() as td:
        tdp = pathlib.Path(td)
        priv, pub_pem, pub_h = _make_test_keypair(tdp)

        # Base & new assets
        base_assets = tdp / "assets_v1"
        new_assets = tdp / "assets_v2"
        (base_assets / "js").mkdir(parents=True)
        (new_assets / "js").mkdir(parents=True)

        # 1) Unchanged asset (must be skipped!)
        same_data = b"body { color: #112233; }\n" * 60
        (base_assets / "style.css").write_bytes(same_data)
        (new_assets / "style.css").write_bytes(same_data)

        # 2) Slightly changed large asset (must become BTGD file_delta!)
        app_v1 = (b"function handlePacket(x) { return x + 1; }\n" * 400)
        app_v2 = app_v1[:5000] + b"// patched v2\n" + app_v1[5000:]
        (base_assets / "js" / "app.js").write_bytes(app_v1)
        (new_assets / "js" / "app.js").write_bytes(app_v2)

        # 3) Brand new asset (must become file_put!)
        (new_assets / "index.html").write_bytes(b"<!doctype html><h1>BTGW v2</h1>\n")

        # 4) Obsolete asset removed in v2 (must emit file_delete!)
        (base_assets / "js" / "obsolete.js").write_bytes(b"console.log('old');\n")

        # Configs
        cfg_wifi = tdp / "wifi.json"
        cfg_wifi.write_text('{"ssid":"lab","psk":"secret"}\n', encoding="utf-8")
        cfg_wg = tdp / "wireguard.json"
        cfg_wg.write_text('{"endpoint":"10.0.0.1:51820"}\n', encoding="utf-8")

        # PEX modules (base + new for delta, plus a raw new PEX)
        pex_base_dir = tdp / "pex_v1"
        pex_base_dir.mkdir()
        pex_v1 = _make_synthetic_pic_pex("pebble_ui", payload_size=8192)
        pex_v2 = pex_v1[:2048] + b"\x90" * 16 + pex_v1[2064:]
        (pex_base_dir / "pebble_ui.h3.pex").write_bytes(pex_v1)
        pex_v2_path = tdp / "pebble_ui.h3.pex"
        pex_v2_path.write_bytes(pex_v2)
        pex_raw_path = tdp / "usb_meter.h3.pex"
        pex_raw_path.write_bytes(_make_synthetic_pic_pex("usb_meter", payload_size=4096))

        # Co-proc binary (compressible)
        coproc_bin = tdp / "btgw-c6.bin"
        coproc_raw = b"ESP32C6_COPROC_IMAGE_BLOCK_" * 600
        coproc_bin.write_bytes(coproc_raw)

        # Base & target RP2350 firmware (mutating leading & trailing 4 KB to test base_body=True!)
        fw_v1 = _make_synthetic_rp2350_fw(32768, major=2, minor=0, patch=4910, tbyb=True, seed=11)
        fw_v2_ba = bytearray(fw_v1)
        fw_v2_ba[0:32] = b"\xAA" * 32          # leading sector 0 changed
        fw_v2_ba[12000:12032] = b"\x55" * 32  # small body patch
        fw_v2_ba[-32:] = b"\xBB" * 32         # trailing 4 KB changed
        fw_v2 = _make_synthetic_rp2350_fw(32768, major=2, minor=0, patch=4920, tbyb=True, seed=11)
        # Keep most of body identical to fw_v1 so BTGD delta is tiny!
        fw_v2_merged = bytearray(fw_v1)
        fw_v2_merged[0:256] = fw_v2[0:256]
        fw_v2_merged[12000:12064] = b"\x77" * 64
        fw_v2_merged[-256:] = b"\xCC" * 256
        fw_v2_bytes = bytes(fw_v2_merged)

        fw_v1_path = tdp / "btgw-v1.bin"
        fw_v2_path = tdp / "btgw-v2.bin"
        fw_v1_path.write_bytes(fw_v1)
        fw_v2_path.write_bytes(fw_v2_bytes)

        # --- Case A: Delta FW + Delta/Full/Deleted assets + PEX + zlib Coproc + TBYB ---
        out_delta_tar = tdp / "release-delta.ota.tar"
        _run_cli(
            "pack",
            "-o", str(out_delta_tar),
            "--version", "2.0.4920",
            "--pkg-id", "20261231-fruitjam-2.0.4920",
            "--board", "adafruit_fruit_jam",
            "--arch", "rp2350-riscv",
            "--pex-arch", "h3",
            "--min-fw-version", "2.0.4800",
            "--key", str(priv),
            "--tbyb-mode", "auto",
            "--tbyb-uplink", "wifi",
            "--tbyb-ping", "10.255.255.1",
            "--tbyb-ble-ready",
            "--tbyb-timeout", "180",
            "--cfg", f"{cfg_wifi}:cfg/wifi.json",
            "--cfg", f"{cfg_wg}:cfg/wireguard.json",
            "--assets-dir", str(new_assets),
            "--assets-base", str(base_assets),
            "--pex", f"{pex_v2_path}:pebble_ui",
            "--pex", f"{pex_raw_path}:usb_meter",
            "--pex-base", str(pex_base_dir),
            "--pex-start-after",
            "--pex-uninstall", "old_mod",
            "--coproc", str(coproc_bin),
            "--coproc-zlib",
            "--fw", str(fw_v2_path),
            "--fw-base", str(fw_v1_path),
        )

        # Verify via CLI with ota_pubkey.h AND offline delta reconstruction!
        _run_cli(
            "verify", str(out_delta_tar),
            "--pubkey", str(pub_h),
            "--assets-base", str(base_assets),
            "--fw-base", str(fw_v1_path),
        )
        # Verify with PEM pubkey too
        _run_cli("verify", str(out_delta_tar), "--pubkey", str(pub_pem))

        # Inspect JSON output
        ins = _run_cli("inspect", str(out_delta_tar), "--json")
        info = json.loads(ins.stdout)
        manifest = info["manifest"]
        member_names = [m["path"] for m in info["members"]]

        # Strict canonical order checks
        assert member_names[0] == "manifest.json"
        assert member_names[1] == "manifest.sig"
        assert member_names[-1].startswith("fw/") and member_names[-1].endswith(".btgd")
        ranks = [ota_pack.member_rank(p) for p in member_names]
        assert ranks == sorted(ranks), f"non-canonical order: {member_names}"

        # Unchanged style.css must NOT be included
        assert not any("style.css" in m for m in member_names)
        # Changed app.js MUST be a BTGD file_delta
        step_by_op = {}
        for st in manifest["steps"]:
            step_by_op.setdefault(st["op"], []).append(st)
        assert len(step_by_op["cfg_put"]) == 2
        assert len(step_by_op["file_delta"]) == 1 and step_by_op["file_delta"][0]["dst"] == "web/js/app.js"
        assert len(step_by_op["file_put"]) == 1 and step_by_op["file_put"][0]["dst"] == "web/index.html"
        assert len(step_by_op["file_delete"]) == 1 and step_by_op["file_delete"][0]["dst"] == "web/js/obsolete.js"
        assert len(step_by_op["pex_install"]) == 2
        assert any(s["encoding"] == "btgd" for s in step_by_op["pex_install"])
        assert any(s["encoding"] == "raw" for s in step_by_op["pex_install"])
        assert len(step_by_op["pex_uninstall"]) == 1
        assert len(step_by_op["coproc_flash"]) == 1 and step_by_op["coproc_flash"][0]["encoding"] == "zlib"
        assert step_by_op["coproc_flash"][0]["phase"] == "pre_confirm"
        assert step_by_op["coproc_flash"][0]["target"] == "esp32c6"
        assert step_by_op["coproc_flash"][0]["uncomp_size"] == len(coproc_raw)
        assert step_by_op["coproc_flash"][0]["size"] < len(coproc_raw) // 10
        assert len(step_by_op["fw_flash"]) == 1 and step_by_op["fw_flash"][0]["encoding"] == "btgd"
        assert manifest["staging"]["min_lfs_free_bytes"] > 0
        assert manifest["staging"]["min_sd_free_bytes"] >= out_delta_tar.stat().st_size + 65536
        assert manifest["tbyb"]["mode"] == "auto"
        assert len(manifest["tbyb"]["gates"]) == 3

        # Standard Python tarfile readability check (POSIX ustar interop!)
        with tarfile.open(fileobj=io.BytesIO(out_delta_tar.read_bytes()), mode="r:") as tf:
            tf_names = tf.getnames()
            assert tf_names == member_names

        # Prove RP2350 base_body=True: corrupt first & last 4 KB of base FW and verify delta still reconstructs!
        mutated_fw_base = tdp / "mutated-base.bin"
        mutated_fw_base.write_bytes((b"\xFF" * 4096) + fw_v1[4096:-4096] + (b"\xEE" * 4096))
        ota_pack.verify_package(
            out_delta_tar.read_bytes(),
            pubkey_path=pub_h,
            fw_base=mutated_fw_base,
            assets_base=base_assets,
        )

        # --- Case B: Full FW + --tbyb-json ---
        out_full_tar = tdp / "release-full.ota.tar"
        tbyb_json = tdp / "tbyb.json"
        tbyb_json.write_text(json.dumps({
            "mode": "hybrid",
            "timeout_s": 120,
            "min_uptime_s": 15,
            "revert_configs_on_fail": True,
            "gates": [{"type": "ble_ready", "timeout_s": 30}],
            "manual_channels": ["pipe"],
        }), encoding="utf-8")
        _run_cli(
            "pack",
            "-o", str(out_full_tar),
            "--board", "pico2_w",
            "--arch", "rp2350-riscv",
            "--key", str(priv),
            "--tbyb-json", str(tbyb_json),
            "--fw", str(fw_v2_path),
        )
        res_full = ota_pack.verify_package(out_full_tar.read_bytes(), pubkey_path=pub_h)
        assert res_full["version"] == "2.0.4920"
        assert res_full["manifest"]["steps"][-1]["encoding"] == "raw"
        assert res_full["manifest"]["tbyb"]["mode"] == "hybrid"

        # --- Case C: Explicit --coproc-phase post_confirm & --coproc-target cyw43439 ---
        out_cyw_tar = tdp / "release-cyw43.ota.tar"
        _run_cli(
            "pack",
            "-o", str(out_cyw_tar),
            "--version", "2.0.4921",
            "--board", "pico2_w",
            "--arch", "rp2350-riscv",
            "--key", str(priv),
            "--coproc", str(coproc_bin),
            "--coproc-phase", "post_confirm",
            "--coproc-target", "cyw43439",
            "--fw", str(fw_v2_path),
        )
        res_cyw = ota_pack.verify_package(out_cyw_tar.read_bytes(), pubkey_path=pub_h)
        csteps = [s for s in res_cyw["manifest"]["steps"] if s["op"] == "coproc_flash"]
        assert len(csteps) == 1
        assert csteps[0]["phase"] == "post_confirm"
        assert csteps[0]["target"] == "cyw43439"

        # Invalid coproc target must be rejected by verify_package
        cyw_members = dict(ota_pack.parse_ustar(out_cyw_tar.read_bytes()))
        bad_m = json.loads(cyw_members["manifest.json"].decode("utf-8"))
        for st in bad_m["steps"]:
            if st["op"] == "coproc_flash":
                st["target"] = "bogus_rf"
        bad_m_raw = (json.dumps(bad_m, indent=2) + "\n").encode("utf-8")
        bad_sig = ota_pack.sign_bytes(bad_m_raw, priv)
        rebuilt_bad = ota_pack.build_ustar([
            ("manifest.json", bad_m_raw),
            ("manifest.sig", bad_sig),
            *[(k, v) for k, v in cyw_members.items() if k not in ("manifest.json", "manifest.sig")],
        ])
        try:
            ota_pack.verify_package(rebuilt_bad, pubkey_path=pub_h)
            raise AssertionError("invalid coproc target should fail verify_package")
        except ValueError as exc:
            assert "coproc target" in str(exc)

    print("  [PASS] test_canonical_pack_and_verify")


# ---------------------------------------------------------------------------
# Test 2: ECDSA signing & tamper / bad-order / oversized-manifest rejections
# ---------------------------------------------------------------------------

def test_crypto_and_tamper_rejection() -> None:
    with tempfile.TemporaryDirectory() as td:
        tdp = pathlib.Path(td)
        priv, _pub_pem, pub_h = _make_test_keypair(tdp)
        # Create a distinct second keypair in a subdir
        td2 = tdp / "key2"
        td2.mkdir()
        _priv_wrong, _pub_pem_wrong, pub_h_wrong = _make_test_keypair(td2)

        cfg = tdp / "wifi.json"
        cfg.write_text('{"ssid":"test"}\n', encoding="utf-8")
        fw = tdp / "fw.bin"
        fw.write_bytes(_make_synthetic_rp2350_fw(16384))

        pkg_tar, _m = ota_pack.pack_package(
            version="2.0.5000",
            board="pico2_w",
            cfg_files=[(cfg, "cfg/wifi.json")],
            fw_path=fw,
            key_path=priv,
        )
        # Valid passes
        ota_pack.verify_package(pkg_tar, pubkey_path=pub_h)

        # Wrong public key fails
        try:
            ota_pack.verify_package(pkg_tar, pubkey_path=pub_h_wrong)
            raise AssertionError("wrong pubkey should fail")
        except ValueError as exc:
            assert "ECDSA" in str(exc) or "FAILED" in str(exc)

        members = ota_pack.parse_ustar(pkg_tar)

        # 1. Tampered manifest.json (1 byte changed, re-tarred with old sig)
        bad_manifest_members = list(members)
        m_bytes = bytearray(bad_manifest_members[0][1])
        m_bytes[m_bytes.index(b"pico2_w")] = ord("P")
        bad_manifest_members[0] = ("manifest.json", bytes(m_bytes))
        try:
            ota_pack.verify_package(ota_pack.build_ustar(bad_manifest_members), pubkey_path=pub_h)
            raise AssertionError("tampered manifest should fail")
        except ValueError as exc:
            assert "ECDSA" in str(exc)

        # 2. Tampered cfg member payload (sig on manifest stays valid, SHA-256 fails!)
        bad_cfg_members = list(members)
        c_bytes = bytearray(bad_cfg_members[2][1])
        c_bytes[0] ^= 0x01
        bad_cfg_members[2] = (bad_cfg_members[2][0], bytes(c_bytes))
        try:
            ota_pack.verify_package(ota_pack.build_ustar(bad_cfg_members), pubkey_path=pub_h)
            raise AssertionError("tampered member payload should fail")
        except ValueError as exc:
            assert "SHA-256 mismatch" in str(exc)

        # 3. Tampered inner firmware signature (manifest re-signed validly, inner FW sig corrupted!)
        bad_fw_members = dict(members)
        fw_path_arc = next(k for k in bad_fw_members if k.startswith("fw/"))
        fw_bad = bytearray(bad_fw_members[fw_path_arc])
        fw_bad[-1] ^= 0xFF
        bad_fw_members[fw_path_arc] = bytes(fw_bad)
        m_obj = json.loads(bad_fw_members["manifest.json"].decode())
        for st in m_obj["steps"]:
            if st.get("file") == fw_path_arc:
                st["sha256"] = ota_pack.sha256_hex(bytes(fw_bad))
        new_m_raw = (json.dumps(m_obj, indent=2) + "\n").encode()
        new_sig = ota_pack.sign_bytes(new_m_raw, priv)
        rebuilt = ota_pack.build_ustar([
            ("manifest.json", new_m_raw),
            ("manifest.sig", new_sig),
            (members[2][0], members[2][1]),
            (fw_path_arc, bytes(fw_bad)),
        ])
        try:
            ota_pack.verify_package(rebuilt, pubkey_path=pub_h)
            raise AssertionError("corrupted inner firmware sig should fail")
        except ValueError as exc:
            assert "inner firmware ECDSA" in str(exc)

        # 4. Bad canonical member order (fw/* before cfg/*)
        swapped = [members[0], members[1], members[3], members[2]]
        try:
            ota_pack.verify_package(ota_pack.build_ustar(swapped), pubkey_path=pub_h)
            raise AssertionError("out-of-order members should fail")
        except ValueError as exc:
            assert "non-canonical" in str(exc)

        # 5. Oversized manifest.json (> 8192 bytes)
        huge_m = json.loads(members[0][1].decode())
        huge_m["padding"] = "X" * 9000
        huge_raw = json.dumps(huge_m).encode()
        assert len(huge_raw) > ota_pack.MAX_MANIFEST_BYTES
        huge_sig = ota_pack.sign_bytes(huge_raw, priv)
        huge_tar = ota_pack.build_ustar([
            ("manifest.json", huge_raw),
            ("manifest.sig", huge_sig),
            members[2],
            members[3],
        ])
        try:
            ota_pack.verify_package(huge_tar, pubkey_path=pub_h)
            raise AssertionError("oversized manifest should fail")
        except ValueError as exc:
            assert "exceeds 8192" in str(exc)

        # 6. Orphan member not referenced in manifest
        orphan_tar = ota_pack.build_ustar([
            members[0],
            members[1],
            members[2],
            ("assets/sneaky.js", b"evil()"),
            members[3],
        ])
        try:
            ota_pack.verify_package(orphan_tar, pubkey_path=pub_h)
            raise AssertionError("orphan member should fail")
        except ValueError as exc:
            assert "orphan" in str(exc)

        # 7. Unsigned policy: forbidden with fw/*, allowed for non-FW dev package
        try:
            ota_pack.pack_package(version="2.0.5000", fw_path=fw, key_path=priv, unsigned=True)
            raise AssertionError("--unsigned with fw should fail")
        except ValueError as exc:
            assert "unsigned" in str(exc).lower()

        dev_tar, _ = ota_pack.pack_package(
            version="2.0.5000",
            cfg_files=[(cfg, "cfg/wifi.json")],
            unsigned=True,
        )
        # Rejected without --allow-unsigned
        try:
            ota_pack.verify_package(dev_tar, pubkey_path=pub_h, allow_unsigned=False)
            raise AssertionError("unsigned package without allow_unsigned should fail")
        except ValueError as exc:
            assert "manifest.sig" in str(exc)
        # Accepted with --allow-unsigned
        res_dev = ota_pack.verify_package(dev_tar, pubkey_path=pub_h, allow_unsigned=True)
        assert res_dev["signed"] is False

    print("  [PASS] test_crypto_and_tamper_rejection")


# ---------------------------------------------------------------------------
# Test 3: MCUboot .ota.mcuboot.bin wrapping & unwrapping ("ustar" @ 32 + 257)
# ---------------------------------------------------------------------------

def test_mcuboot_envelope() -> None:
    with tempfile.TemporaryDirectory() as td:
        tdp = pathlib.Path(td)
        priv, _pub_pem, pub_h = _make_test_keypair(tdp)
        fw = tdp / "fw.bin"
        fw.write_bytes(_make_synthetic_rp2350_fw(16384, major=2, minor=0, patch=4950))

        tar_path = tdp / "pkg.ota.tar"
        mc_path = tdp / "pkg.ota.mcuboot.bin"
        _run_cli(
            "pack",
            "-o", str(tar_path),
            "--version", "2.0.4950",
            "--key", str(priv),
            "--fw", str(fw),
            "--mcuboot",
            "--mcuboot-out", str(mc_path),
        )

        mc_bytes = mc_path.read_bytes()
        assert struct.unpack_from("<I", mc_bytes, 0)[0] == ota_delta.MCUBOOT_MAGIC
        # Critical spec invariant: "ustar" detectable at offset 32 + 257 = 289!
        assert mc_bytes[32 + 257 : 32 + 262] == b"ustar", (
            f"expected b'ustar' at offset 289, got {mc_bytes[289:294]!r}"
        )

        # Verify & inspect work transparently on MCUboot-wrapped file
        res = ota_pack.verify_package(mc_bytes, pubkey_path=pub_h)
        assert res["mcuboot"] is not None
        assert res["mcuboot"]["version"] == "2.0.4950"
        _run_cli("verify", str(mc_path), "--pubkey", str(pub_h))
        _run_cli("inspect", str(mc_path), "--json")

        # Tamper a byte inside the wrapped tar -> MCUboot TLV SHA-256 fails immediately
        corrupt = bytearray(mc_bytes)
        corrupt[400] ^= 0x01
        try:
            ota_pack.verify_package(bytes(corrupt), pubkey_path=pub_h)
            raise AssertionError("corrupt MCUboot envelope should fail")
        except ValueError as exc:
            assert "SHA-256" in str(exc)

    print("  [PASS] test_mcuboot_envelope")


# ---------------------------------------------------------------------------
# Test 4: Mode C split into chained stages under tight LittleFS budget
# ---------------------------------------------------------------------------

def test_mode_c_split() -> None:
    with tempfile.TemporaryDirectory() as td:
        tdp = pathlib.Path(td)
        priv, _pub_pem, pub_h = _make_test_keypair(tdp)

        base_assets = tdp / "assets_v1"
        new_assets = tdp / "assets_v2"
        base_assets.mkdir()
        new_assets.mkdir()

        # 6 assets of ~10 KB each (cannot all fit in a 40 KB LittleFS budget at once!)
        for i in range(6):
            data = bytes(((i * 53 + j * 17) & 0xFF) for j in range(10000))
            (new_assets / f"chunk{i}.bin").write_bytes(data)
        # 1 obsolete asset -> file_delete (must go in Stage 1!)
        (base_assets / "old.js").write_bytes(b"old")

        cfg = tdp / "wifi.json"
        cfg.write_text('{"ssid":"split-net"}\n', encoding="utf-8")
        fw = tdp / "fw.bin"
        fw.write_bytes(_make_synthetic_rp2350_fw(16384, major=2, minor=0, patch=4960))

        full_pkg = tdp / "big.ota.tar"
        _run_cli(
            "pack",
            "-o", str(full_pkg),
            "--version", "2.0.4960",
            "--pkg-id", "20261231-picow-2.0.4960",
            "--board", "pico_w",
            "--key", str(priv),
            "--tbyb-mode", "auto",
            "--tbyb-ping", "10.0.0.1",
            "--cfg", f"{cfg}:cfg/wifi.json",
            "--assets-dir", str(new_assets),
            "--assets-base", str(base_assets),
            "--fw", str(fw),
        )

        orig_info = ota_pack.verify_package(full_pkg.read_bytes(), pubkey_path=pub_h)
        orig_lfs = orig_info["manifest"]["staging"]["min_lfs_free_bytes"]
        budget = 40960  # 40 KB LittleFS free
        assert orig_lfs > budget, f"expected original min_lfs ({orig_lfs}) > budget ({budget})"

        stages_dir = tdp / "stages"
        _run_cli(
            "split", str(full_pkg),
            "--max-lfs-free", str(budget),
            "-o", str(stages_dir) + "/",
            "--key", str(priv),
            "--mcuboot",
        )

        stage_files = sorted(stages_dir.glob("*-stage*.ota.tar"))
        assert len(stage_files) >= 4, f"expected >= 4 stages, got {len(stage_files)}"

        prev_id = ""
        all_step_ids: list[str] = []
        for idx, sf in enumerate(stage_files, start=1):
            v = ota_pack.verify_package(sf.read_bytes(), pubkey_path=pub_h)
            m = v["manifest"]
            chain = m["stage_chain"]
            assert chain["index"] == idx
            assert chain["total"] == len(stage_files)
            assert chain["requires_pkg_id"] == prev_id
            assert m["staging"]["min_lfs_free_bytes"] <= budget, (
                f"stage {idx} min_lfs={m['staging']['min_lfs_free_bytes']} > {budget}"
            )

            ops = [s["op"] for s in m["steps"]]
            if idx == 1:
                assert "file_delete" in ops
                assert "cfg_put" in ops
                assert "fw_flash" in ops
                assert "file_put" not in ops
                assert "tbyb" in m
            else:
                assert "fw_flash" not in ops
                assert "tbyb" not in m
                assert "file_put" in ops

            # MCUboot companion also exists & verifies
            mc_f = pathlib.Path(str(sf) + ".mcuboot.bin")
            assert mc_f.is_file()
            ota_pack.verify_package(mc_f.read_bytes(), pubkey_path=pub_h)

            all_step_ids.extend(s["id"] for s in m["steps"])
            prev_id = m["pkg_id"]

        orig_step_ids = [s["id"] for s in orig_info["manifest"]["steps"]]
        assert sorted(all_step_ids) == sorted(orig_step_ids)

        # Budget smaller than a single file must fail loudly
        _run_cli(
            "split", str(full_pkg),
            "--max-lfs-free", "8192",
            "-o", str(tdp / "fail_split"),
            "--key", str(priv),
            expect_ok=False,
        )

    print("  [PASS] test_mode_c_split")


# ---------------------------------------------------------------------------
# Test 5: mklfs_host + RP2350 Factory UF2 (non-TBYB guard, UF2 decode,
#         LittleFS mount & hash verification, PEX PXI1 verification)
# ---------------------------------------------------------------------------

def test_factory_rp2350_and_mklfs() -> None:
    with tempfile.TemporaryDirectory() as td:
        tdp = pathlib.Path(td)

        # 1. Verify mklfs_host compiles cleanly with -O2 -Wall -Wextra -Werror
        mklfs_exe = ota_pack.ensure_mklfs_host()
        assert mklfs_exe.is_file()

        # Prepare assets, cfg, lua, PEX, non-TBYB fw, TBYB fw, Wi-Fi blob
        assets_dir = tdp / "web"
        (assets_dir / "js").mkdir(parents=True)
        (assets_dir / "index.html.gz").write_bytes(b"\x1f\x8bFAKE_INDEX_GZ_PAYLOAD" * 10)
        (assets_dir / "js" / "app.js.gz").write_bytes(b"\x1f\x8bFAKE_APP_JS_GZ_PAYLOAD" * 50)

        cfg_wifi = tdp / "wifi.json"
        cfg_wifi.write_text('{"ssid":"factory-ap","psk":"12345678"}\n', encoding="utf-8")

        lua_dir = tdp / "lua"
        lua_dir.mkdir()
        (lua_dir / "boot.lua").write_text('print("hello from factory lua")\n', encoding="utf-8")

        pex_path = tdp / "demo.c5.pex"
        pex_path.write_bytes(_make_synthetic_pic_pex("demo_mod", payload_size=3072))

        fw_non_tbyb = tdp / "btgw-factory.bin"
        fw_non_tbyb_bytes = _make_synthetic_rp2350_fw(24576, major=2, minor=0, patch=4930, tbyb=False)
        fw_non_tbyb.write_bytes(fw_non_tbyb_bytes)

        fw_tbyb = tdp / "btgw-tbyb.bin"
        fw_tbyb.write_bytes(_make_synthetic_rp2350_fw(24576, major=2, minor=0, patch=4930, tbyb=True))

        wifi_blob = tdp / "wifi_blob.bin"
        wifi_blob_bytes = bytes((i * 7 + 3) & 0xFF for i in range(8192))
        wifi_blob.write_bytes(wifi_blob_bytes)

        # 2. TBYB firmware MUST be rejected by factory builder!
        _run_cli(
            "factory",
            "-o", str(tdp / "should-fail.uf2"),
            "--partitions", str(REPO_ROOT / "partitions.json"),
            "--fw", str(fw_tbyb),
            "--wifi-blob", str(wifi_blob),
            expect_ok=False,
        )

        # 3. Build RP2350 Pico 2 W factory UF2 (partitions.json: LittleFS @ 2368K 1200K, PEX @ 3568K 512K)
        out_uf2 = tdp / "btgw-pico2w-2.0.4930-factory.uf2"
        res_proc = _run_cli(
            "factory",
            "-o", str(out_uf2),
            "--partitions", str(REPO_ROOT / "partitions.json"),
            "--fw", str(fw_non_tbyb),
            "--wifi-blob", str(wifi_blob),
            "--assets-dir", str(assets_dir),
            "--cfg", f"{cfg_wifi}:cfg/wifi.json",
            "--lua-dir", str(lua_dir),
            "--pex", str(pex_path),
            "--board", "pico2_w",
            "--arch", "rp2350-riscv",
            "--pkg-id", "20261231-pico2w-factory-2.0.4930",
            "--json",
        )
        fres = json.loads(res_proc.stdout)
        assert fres["ok"] is True and fres["version"] == "2.0.4930"

        # 4. Decode UF2 blocks & reconstruct flash image!
        fam_id, pages = ota_pack.decode_uf2(out_uf2.read_bytes())
        assert fam_id == ota_pack.UF2_FAMILY_ABSOLUTE

        def extract_region(flash_off: int, length: int) -> bytes:
            buf = bytearray(b"\xFF" * length)
            base_xip = ota_pack.XIP_BASE + flash_off
            for addr, page in pages.items():
                if base_xip <= addr < base_xip + length:
                    rel = addr - base_xip
                    take = min(len(page), length - rel)
                    buf[rel : rel + take] = page[:take]
            return bytes(buf)

        # Partition table at 0x10000000
        pt_region = extract_region(0, 256)
        assert struct.unpack_from("<I", pt_region, 0)[0] == ota_pack.PICOBIN_BLOCK_MARKER_START

        # Main A firmware at 64K
        fw_decoded = extract_region(64 * 1024, len(fw_non_tbyb_bytes))
        assert fw_decoded == fw_non_tbyb_bytes

        # Wi-Fi blob at 2112K
        wb_decoded = extract_region(2112 * 1024, len(wifi_blob_bytes))
        assert wb_decoded == wifi_blob_bytes

        # LittleFS partition at 2368K (1200K = 300 blocks) -> mount & verify via mklfs_host!
        lfs_size = 1200 * 1024
        lfs_decoded_path = tdp / "decoded_lfs.bin"
        lfs_decoded_path.write_bytes(extract_region(2368 * 1024, lfs_size))
        ver = ota_pack.verify_littlefs_image(lfs_decoded_path, size_bytes=lfs_size)
        assert ver["ok"] is True
        assert ver["block_size"] == 4096
        assert ver["block_count"] == 300
        by_path = {f["path"]: f for f in ver["files"]}

        expected_files = {
            "web/index.html.gz": (assets_dir / "index.html.gz").read_bytes(),
            "web/js/app.js.gz": (assets_dir / "js" / "app.js.gz").read_bytes(),
            "cfg/wifi.json": cfg_wifi.read_bytes(),
            "lua/boot.lua": (lua_dir / "boot.lua").read_bytes(),
        }
        for vpath, expected_bytes in expected_files.items():
            assert vpath in by_path, f"missing {vpath} in LittleFS image"
            assert by_path[vpath]["size"] == len(expected_bytes)
            assert by_path[vpath]["sha256"] == ota_pack.sha256_hex(expected_bytes)

        assert "ota/last_completed.json" in by_path
        assert by_path["ota/last_completed.json"]["size"] > 100

        # PEX partition at 3568K (512K) -> verify PXI1 index magic & CRC32!
        pex_region = extract_region(3568 * 1024, 512 * 1024)
        ix_magic, ix_seq, ix_n, ix_esize, ix_secs = struct.unpack_from("<IIHHI", pex_region, 0)
        assert ix_magic == ota_pack.PEX_IX_MAGIC
        assert ix_seq == 1 and ix_n == 1 and ix_esize == 88 and ix_secs == 128
        hdr_stored_crc, = struct.unpack_from("<I", pex_region, 60)
        hdr_zero = pex_region[:60] + b"\x00\x00\x00\x00"
        calc_crc = zlib.crc32(pex_region[64 : 64 + 88], zlib.crc32(hdr_zero)) & 0xFFFFFFFF
        assert calc_crc == hdr_stored_crc

        # 5. Also verify Fruit Jam layout (partitions_fruit_jam.json: no Wi-Fi blob, 12208K LittleFS)
        fj_uf2 = tdp / "btgw-fruitjam-factory.uf2"
        fj_proc = _run_cli(
            "factory",
            "-o", str(fj_uf2),
            "--partitions", str(REPO_ROOT / "partitions_fruit_jam.json"),
            "--fw", str(fw_non_tbyb),
            "--assets-dir", str(assets_dir),
            "--board", "adafruit_fruit_jam",
            "--json",
        )
        fj_res = json.loads(fj_proc.stdout)
        assert fj_res["regions"]["wifi_blob"] is None
        assert fj_res["regions"]["littlefs"]["size"] == 12208 * 1024
        # Sparse UF2 keeps Fruit Jam image compact (< 256 KB instead of 24 MB!)
        assert fj_uf2.stat().st_size < 256 * 1024

    print("  [PASS] test_factory_rp2350_and_mklfs")


# ---------------------------------------------------------------------------
# Test 6: ESP32 merged factory .bin @ 0x0 + flasher_args.json + LittleFS verify
# ---------------------------------------------------------------------------

def test_factory_esp32() -> None:
    with tempfile.TemporaryDirectory() as td:
        tdp = pathlib.Path(td)

        # Synthetic ESP-IDF bootloader, ota_data, app (with esp_app_desc_t version!)
        bl_bytes = b"\xE9" + bytes((i * 19) & 0xFF for i in range(4095))
        od_bytes = b"\xFF" * 0x2000
        app_ba = bytearray(16384)
        app_ba[0] = 0xE9
        struct.pack_into("<I", app_ba, 32, 0xABCD5432)  # esp_app_desc_t magic
        app_ba[48:56] = b"2.0.4940"
        app_bytes = bytes(app_ba)

        bl_p = tdp / "bootloader.bin"
        od_p = tdp / "ota_data_initial.bin"
        app_p = tdp / "btgw-esp32c5.bin"
        bl_p.write_bytes(bl_bytes)
        od_p.write_bytes(od_bytes)
        app_p.write_bytes(app_bytes)

        assets_dir = tdp / "web"
        assets_dir.mkdir()
        (assets_dir / "index.html").write_bytes(b"<h1>ESP32-C5 BTGW</h1>\n")
        cfg_wifi = tdp / "wifi.json"
        cfg_wifi.write_text('{"ssid":"esp-lab"}\n', encoding="utf-8")
        pex_p = tdp / "ble_demo.c5.pex"
        pex_p.write_bytes(_make_synthetic_pic_pex("ble_demo", payload_size=2048))

        out_bin = tdp / "btgw-esp32c5-2.0.4940-factory.bin"
        fa_path = tdp / "flasher_args.json"

        proc = _run_cli(
            "factory",
            "-o", str(out_bin),
            "--esp-partitions", str(REPO_ROOT / "esp32c5" / "partitions.csv"),
            "--bootloader", str(bl_p),
            "--ota-data", str(od_p),
            "--app", str(app_p),
            "--assets-dir", str(assets_dir),
            "--cfg", f"{cfg_wifi}:cfg/wifi.json",
            "--pex", str(pex_p),
            "--chip", "esp32c5",
            "--flash-size", "4MB",
            "--flasher-args", str(fa_path),
            "--json",
        )
        res = json.loads(proc.stdout)
        assert res["ok"] is True and res["version"] == "2.0.4940"

        merged = out_bin.read_bytes()
        # Verify exact partition offsets from esp32c5/partitions.csv
        assert merged[0x2000 : 0x2000 + len(bl_bytes)] == bl_bytes
        assert merged[0x8000 : 0x8002] == b"\xAA\x50"  # ESP partition table magic
        assert merged[0xF000 : 0xF000 + len(od_bytes)] == od_bytes
        assert merged[0x20000 : 0x20000 + len(app_bytes)] == app_bytes

        # Extract LittleFS slice [0x320000 : 0x380000] (384 KB = 96 blocks) and mount with mklfs_host!
        lfs_slice = tdp / "esp_lfs.bin"
        lfs_slice.write_bytes(merged[0x320000 : 0x320000 + 0x60000])
        ver = ota_pack.verify_littlefs_image(lfs_slice, size_bytes=0x60000)
        assert ver["ok"] is True and ver["block_count"] == 96
        by_path = {f["path"]: f for f in ver["files"]}
        assert by_path["web/index.html"]["sha256"] == ota_pack.sha256_hex(b"<h1>ESP32-C5 BTGW</h1>\n")
        assert by_path["cfg/wifi.json"]["sha256"] == ota_pack.sha256_hex(cfg_wifi.read_bytes())
        assert "ota/last_completed.json" in by_path

        # Verify PEX slice at 0x380000
        assert struct.unpack_from("<I", merged, 0x380000)[0] == ota_pack.PEX_IX_MAGIC

        # Verify flasher_args.json
        fa = json.loads(fa_path.read_text(encoding="utf-8"))
        assert fa["flash_files"]["0x0"] == out_bin.name
        assert fa["extra_esptool_args"]["chip"] == "esp32c5"
        assert fa["flash_settings"]["flash_size"] == "4MB"
        assert fa["factory_image"]["sha256"] == ota_pack.sha256_hex(merged)
        assert fa["factory_image"]["size"] == len(merged)

    print("  [PASS] test_factory_esp32")


# ---------------------------------------------------------------------------
# Test 7: PC Full-Tar Release Caching, diff-tar, Lookup & Auto-Delta Deploy
# ---------------------------------------------------------------------------

def test_tar_cache_diff_tar_and_auto_delta() -> None:
    with tempfile.TemporaryDirectory() as td:
        tdp = pathlib.Path(td)
        priv, _pub_pem, pub_h = _make_test_keypair(tdp)
        cache_dir = tdp / "ota-cache"

        # --- Prepare v1.0 and v1.1 inputs ---
        # Firmware: RP2350 v1.0 and v1.1 (mutating leading 4 KB, middle body, and trailing 4 KB)
        fw_v10 = _make_synthetic_rp2350_fw(32768, major=1, minor=0, patch=10, tbyb=True, seed=23)
        fw_v11_hdr = _make_synthetic_rp2350_fw(32768, major=1, minor=1, patch=0, tbyb=True, seed=23)
        fw_v11_ba = bytearray(fw_v10)
        fw_v11_ba[0:256] = fw_v11_hdr[0:256]
        fw_v11_ba[10000:10096] = b"\x5A" * 96
        fw_v11_ba[-256:] = b"\xD5" * 256
        fw_v11 = bytes(fw_v11_ba)

        fw_v10_p = tdp / "btgw-1.0.10.bin"
        fw_v11_p = tdp / "btgw-1.1.0.bin"
        fw_v10_p.write_bytes(fw_v10)
        fw_v11_p.write_bytes(fw_v11)

        # Web assets: unchanged, modified (large compressible diff), added, deleted
        assets_v10 = tdp / "web_v10"
        assets_v11 = tdp / "web_v11"
        (assets_v10 / "js").mkdir(parents=True)
        (assets_v11 / "js").mkdir(parents=True)

        unchanged_css = b"/* stable stylesheet */\nbody { margin: 0; padding: 0; }\n" * 80
        (assets_v10 / "style.css").write_bytes(unchanged_css)
        (assets_v11 / "style.css").write_bytes(unchanged_css)

        app_v10 = b"export function render(frame) { return frame.seq + 1; }\n" * 400
        app_v11 = app_v10[:6000] + b"// v1.1 optimization\n" + app_v10[6000:]
        (assets_v10 / "js" / "app.js").write_bytes(app_v10)
        (assets_v11 / "js" / "app.js").write_bytes(app_v11)

        removed_js = b"console.log('deprecated in 1.1');\n" * 20
        (assets_v10 / "js" / "legacy.js").write_bytes(removed_js)

        added_html = b"<!doctype html><h1>BTGW v1.1 Dashboard</h1>\n" * 10
        (assets_v11 / "dashboard.html").write_bytes(added_html)

        # Binary PEX modules: 1 unchanged, 1 modified, 1 brand new
        pex_same = _make_synthetic_pic_pex("usb_meter", payload_size=6144)
        pex_mod_v10 = _make_synthetic_pic_pex("pebble_ui", payload_size=12288)
        pex_mod_v11 = pex_mod_v10[:4096] + b"\x42" * 32 + pex_mod_v10[4128:]
        pex_new_v11 = _make_synthetic_pic_pex("km003c", payload_size=4096)

        pex_same_p = tdp / "usb_meter.h3.pex"
        pex_mod_v10_p = tdp / "v10_pebble_ui.h3.pex"
        pex_mod_v11_dir = tdp / "pex_v11"
        pex_v10_dir = tdp / "pex_v10"
        pex_v10_dir.mkdir()
        pex_mod_v11_dir.mkdir()
        pex_same_p.write_bytes(pex_same)
        (pex_v10_dir / "pebble_ui.h3.pex").write_bytes(pex_mod_v10)
        (pex_mod_v11_dir / "pebble_ui.h3.pex").write_bytes(pex_mod_v11)
        (pex_mod_v11_dir / "km003c.h3.pex").write_bytes(pex_new_v11)

        # Config + Coproc carried forward from v1.1
        cfg_wifi = tdp / "wifi.json"
        cfg_wifi.write_text('{"ssid":"lab-v11","psk":"pw"}\n', encoding="utf-8")
        coproc_bin = tdp / "btgw-c6.bin"
        coproc_raw = b"C6_FW_PAYLOAD_V11_" * 200
        coproc_bin.write_bytes(coproc_raw)

        # --- 1. Pack full v1.0 & full v1.1 into --cache-dir ---
        v10_tar = tdp / "release-1.0.10.full.ota.tar"
        p10 = _run_cli(
            "pack",
            "-o", str(v10_tar),
            "--version", "1.0.10",
            "--pkg-id", "20261231-fruitjam-1.0.10",
            "--board", "adafruit_fruit_jam",
            "--arch", "rp2350-riscv",
            "--pex-arch", "h3",
            "--key", str(priv),
            "--assets-dir", str(assets_v10),
            "--pex", f"{pex_same_p}:usb_meter",
            "--pex", f"{pex_v10_dir / 'pebble_ui.h3.pex'}:pebble_ui",
            "--fw", str(fw_v10_p),
            "--cache-dir", str(cache_dir),
        )
        assert "cached full release:" in p10.stdout

        v11_tar = tdp / "release-1.1.0.full.ota.tar"
        p11 = _run_cli(
            "pack",
            "-o", str(v11_tar),
            "--version", "1.1.0",
            "--pkg-id", "20261231-fruitjam-1.1.0",
            "--board", "adafruit_fruit_jam",
            "--arch", "rp2350-riscv",
            "--pex-arch", "h3",
            "--key", str(priv),
            "--tbyb-mode", "auto",
            "--tbyb-uplink", "wifi",
            "--cfg", f"{cfg_wifi}:cfg/wifi.json",
            "--assets-dir", str(assets_v11),
            "--pex", f"{pex_same_p}:usb_meter",
            "--pex", f"{pex_mod_v11_dir / 'pebble_ui.h3.pex'}:pebble_ui",
            "--pex", f"{pex_mod_v11_dir / 'km003c.h3.pex'}:km003c",
            "--pex-start-after",
            "--coproc", str(coproc_bin),
            "--coproc-zlib",
            "--fw", str(fw_v11_p),
            "--cache-dir", str(cache_dir),
        )
        assert "cached full release:" in p11.stdout

        # --no-cache must NOT archive a copy
        v12_nocache = tdp / "release-1.2.0.full.ota.tar"
        _run_cli(
            "pack",
            "-o", str(v12_nocache),
            "--version", "1.2.0",
            "--board", "adafruit_fruit_jam",
            "--arch", "rp2350-riscv",
            "--key", str(priv),
            "--fw", str(fw_v11_p),
            "--cache-dir", str(cache_dir),
            "--no-cache",
        )
        assert ota_pack.lookup_cached_full_tar(
            board="adafruit_fruit_jam", arch="rp2350-riscv", version="1.2.0", cache_dir=cache_dir
        ) is None

        # Verify cache file naming & index.json
        expected_v10_cached = cache_dir / "adafruit_fruit_jam__rp2350-riscv__1.0.10.full.ota.tar"
        expected_v11_cached = cache_dir / "adafruit_fruit_jam__rp2350-riscv__1.1.0.full.ota.tar"
        assert expected_v10_cached.is_file()
        assert expected_v11_cached.is_file()
        idx_json = json.loads((cache_dir / "index.json").read_text(encoding="utf-8"))
        assert idx_json["schema"] == ota_pack.CACHE_INDEX_SCHEMA

        # --- 2. Test cache lookup by (board, arch, version), fw_sha256 (raw + RP2350 body), & pkg_id ---
        hit_ver = ota_pack.lookup_cached_full_tar(
            board="adafruit_fruit_jam",
            arch="rp2350-riscv",
            version="1.0.10",
            cache_dir=cache_dir,
        )
        assert hit_ver == expected_v10_cached

        # Raw FW SHA-256 lookup
        hit_fw_raw = ota_pack.lookup_cached_full_tar(
            fw_sha256=ota_pack.sha256_hex(fw_v10),
            cache_dir=cache_dir,
        )
        assert hit_fw_raw == expected_v10_cached

        # RP2350 canonical body SHA-256 lookup (base[4096:-4096])
        fw_v10_body_sha = ota_pack.sha256_hex(fw_v10[4096:-4096])
        hit_fw_body = ota_pack.lookup_cached_full_tar(
            fw_sha256=fw_v10_body_sha,
            cache_dir=cache_dir,
        )
        assert hit_fw_body == expected_v10_cached

        # pkg_id lookup
        hit_pid = ota_pack.lookup_cached_full_tar(
            pkg_id="20261231-fruitjam-1.0.10",
            cache_dir=cache_dir,
        )
        assert hit_pid == expected_v10_cached

        # Mismatched board must NOT falsely match!
        assert ota_pack.lookup_cached_full_tar(
            board="pico2_w",
            arch="rp2350-riscv",
            version="1.0.10",
            cache_dir=cache_dir,
        ) is None

        # --- 3. Test `diff-tar` CLI (with --mcuboot) ---
        delta_tar_p = tdp / "update-1.0.10-to-1.1.0.delta.ota.tar"
        _run_cli(
            "diff-tar",
            str(expected_v10_cached),
            str(expected_v11_cached),
            "-o", str(delta_tar_p),
            "--key", str(priv),
            "--mcuboot",
        )
        delta_mc_p = pathlib.Path(str(delta_tar_p) + ".mcuboot.bin")
        assert delta_tar_p.is_file() and delta_mc_p.is_file()
        assert delta_tar_p.stat().st_size < expected_v11_cached.stat().st_size // 2

        # Verify via CLI with --base-tar (reconstructs FW + asset + PEX deltas!)
        vproc = _run_cli(
            "verify",
            str(delta_tar_p),
            "--pubkey", str(pub_h),
            "--base-tar", str(expected_v10_cached),
            "--json",
        )
        vres = json.loads(vproc.stdout)
        assert vres["ok"] is True and vres["signed"] is True
        assert vres["deltas_verified"] == 3  # 1 asset delta + 1 binary PEX delta + 1 FW delta

        # Verify MCUboot companion too
        _run_cli("verify", str(delta_mc_p), "--pubkey", str(pub_h), "--base-tar", str(expected_v10_cached))

        # Inspect delta manifest & members in detail
        delta_bytes = delta_tar_p.read_bytes()
        delta_members = dict(ota_pack.parse_ustar(delta_bytes))
        dman = json.loads(delta_members["manifest.json"].decode("utf-8"))
        dsteps = dman["steps"]
        by_op: dict[str, list[dict]] = {}
        for st in dsteps:
            by_op.setdefault(st["op"], []).append(st)

        # Unchanged style.css and unchanged usb_meter PEX MUST be skipped (0 bytes!)
        assert not any("style.css" in m for m in delta_members)
        assert not any("usb_meter" in m for m in delta_members)
        assert not any(st.get("dst") == "web/style.css" for st in dsteps)
        assert not any(st.get("name") == "usb_meter" for st in dsteps)

        # Modified app.js -> file_delta (btgd + base_sha256)
        assert len(by_op["file_delta"]) == 1
        fd_st = by_op["file_delta"][0]
        assert fd_st["dst"] == "web/js/app.js"
        assert fd_st["encoding"] == "btgd"
        assert fd_st["base_sha256"] == ota_pack.sha256_hex(app_v10)
        assert fd_st["target_sha256"] == ota_pack.sha256_hex(app_v11)

        # Added dashboard.html -> file_put
        assert len(by_op["file_put"]) == 1
        assert by_op["file_put"][0]["dst"] == "web/dashboard.html"

        # Deleted legacy.js -> file_delete
        assert len(by_op["file_delete"]) == 1
        assert by_op["file_delete"][0]["dst"] == "web/js/legacy.js"

        # Binary PEX: pebble_ui -> btgd delta, km003c -> raw new, usb_meter -> skipped
        pex_steps = {s["name"]: s for s in by_op["pex_install"]}
        assert set(pex_steps.keys()) == {"pebble_ui", "km003c"}
        assert pex_steps["pebble_ui"]["encoding"] == "btgd"
        assert pex_steps["pebble_ui"]["base_sha256"] == ota_pack.sha256_hex(pex_mod_v10)
        assert pex_steps["pebble_ui"]["target_sha256"] == ota_pack.sha256_hex(pex_mod_v11)
        assert pex_steps["km003c"]["encoding"] == "raw"

        # Firmware -> btgd + target.base_fw_sha256 (RP2350 base_body!)
        assert len(by_op["fw_flash"]) == 1
        fw_st = by_op["fw_flash"][0]
        assert fw_st["encoding"] == "btgd"
        assert fw_st["base_sha256"] == fw_v10_body_sha
        assert dman["target"]["base_fw_sha256"] == fw_v10_body_sha
        assert fw_st["target_sha256"] == ota_pack.sha256_hex(fw_v11)

        # Carried-forward cfg, coproc, tbyb, recomputed min_lfs_free_bytes
        assert len(by_op["cfg_put"]) == 1 and by_op["cfg_put"][0]["dst"] == "cfg/wifi.json"
        assert len(by_op["coproc_flash"]) == 1 and by_op["coproc_flash"][0]["encoding"] == "zlib"
        assert dman["tbyb"]["mode"] == "auto"
        assert dman["staging"]["min_lfs_free_bytes"] == ota_pack.compute_min_lfs_free_bytes(dsteps)

        # --- 4. Reconstruct EVERY SINGLE target file byte-for-byte from v1.0 full tar! ---
        _, _, base_assets, base_pex, _, base_fw = ota_pack._index_full_tar_contents(
            expected_v10_cached.read_bytes()
        )
        _, _, tgt_assets, tgt_pex, _, tgt_fw = ota_pack._index_full_tar_contents(
            expected_v11_cached.read_bytes()
        )
        assert base_fw is not None and tgt_fw is not None

        # Simulate applying delta tar onto v1.0 state
        sim_assets = dict(base_assets)
        sim_pex = dict(base_pex)
        sim_fw = base_fw

        for st in dsteps:
            op = st["op"]
            if op == "file_delta":
                dst = st["dst"]
                assert ota_pack.sha256_hex(sim_assets[dst]) == st["base_sha256"]
                sim_assets[dst] = ota_delta.apply_btgd(sim_assets[dst], delta_members[st["file"]])
            elif op == "file_put":
                sim_assets[st["dst"]] = delta_members[st["file"]]
            elif op == "file_delete":
                sim_assets.pop(st["dst"], None)
            elif op == "pex_install":
                name = st["name"]
                if st["encoding"] == "btgd":
                    assert ota_pack.sha256_hex(sim_pex[name]) == st["base_sha256"]
                    sim_pex[name] = ota_delta.apply_btgd(sim_pex[name], delta_members[st["file"]])
                else:
                    sim_pex[name] = delta_members[st["file"]]
            elif op == "fw_flash":
                # Also prove RP2350 base_body works even with mutated first & last 4 KB!
                mutated_base_fw = (b"\xFF" * 4096) + base_fw[4096:-4096] + (b"\xEE" * 4096)
                sim_fw = ota_delta.apply_btgd(mutated_base_fw, delta_members[st["file"]])

        assert sim_assets == tgt_assets, "reconstructed assets differ from target v1.1 full tar!"
        assert sim_pex == tgt_pex, "reconstructed PEX modules differ from target v1.1 full tar!"
        assert sim_fw == tgt_fw, "reconstructed firmware differs from target v1.1 full tar!"

        # --- 5. Test Auto-Delta deploy payload preparation ---
        v11_full_bytes = expected_v11_cached.read_bytes()

        # 5a. Device running v1.0.10 (matched by board+arch+version) -> auto-delta generated!
        up_bytes, up_man, meta = ota_pack.prepare_deploy_payload(
            v11_full_bytes,
            {"board": "adafruit_fruit_jam", "arch": "rp2350-riscv", "version": "1.0.10"},
            cache_dir=cache_dir,
            key_path=priv,
            auto_delta=True,
        )
        assert meta["auto_delta"] is True and meta["reason"] == "ok"
        assert len(up_bytes) < len(v11_full_bytes) // 2
        assert not ota_pack.is_full_ota_package(up_man)
        ota_pack.verify_package(up_bytes, pubkey_path=pub_h, base_tar=expected_v10_cached)

        # 5b. Device matched strictly by running_fw_sha256 (even if version string is blank!)
        up_bytes_sha, _, meta_sha = ota_pack.prepare_deploy_payload(
            v11_full_bytes,
            {"board": "", "arch": "", "version": "", "running_fw_sha256": fw_v10_body_sha},
            cache_dir=cache_dir,
            key_path=priv,
            auto_delta=True,
        )
        assert meta_sha["auto_delta"] is True
        ota_pack.verify_package(up_bytes_sha, pubkey_path=pub_h, base_tar=expected_v10_cached)

        # 5c. Same version on board -> falls back to full tar
        up_same, _, meta_same = ota_pack.prepare_deploy_payload(
            v11_full_bytes,
            {"board": "adafruit_fruit_jam", "arch": "rp2350-riscv", "version": "1.1.0"},
            cache_dir=cache_dir,
            key_path=priv,
            auto_delta=True,
        )
        assert meta_same["auto_delta"] is False and meta_same["reason"] == "same_version"
        assert up_same == v11_full_bytes

        # 5d. Unknown version not in cache -> falls back to full tar
        up_miss, _, meta_miss = ota_pack.prepare_deploy_payload(
            v11_full_bytes,
            {"board": "adafruit_fruit_jam", "arch": "rp2350-riscv", "version": "0.9.0"},
            cache_dir=cache_dir,
            key_path=priv,
            auto_delta=True,
        )
        assert meta_miss["auto_delta"] is False and meta_miss["reason"] == "cache_miss"
        assert up_miss == v11_full_bytes

        # 5e. --no-auto-delta -> pushes full tar as-is
        up_dis, _, meta_dis = ota_pack.prepare_deploy_payload(
            v11_full_bytes,
            {"board": "adafruit_fruit_jam", "arch": "rp2350-riscv", "version": "1.0.10"},
            cache_dir=cache_dir,
            key_path=priv,
            auto_delta=False,
        )
        assert meta_dis["auto_delta"] is False and meta_dis["reason"] == "disabled"
        assert up_dis == v11_full_bytes

    print("  [PASS] test_tar_cache_diff_tar_and_auto_delta")


def main() -> int:
    global _TEST_DEFAULT_CACHE_DIR
    print("Running BTGW-OTA v1 host test suite (test/host/ota_pack_test.py)...")
    with tempfile.TemporaryDirectory(prefix="btgw-ota-test-cache-") as tmp_cache:
        _TEST_DEFAULT_CACHE_DIR = tmp_cache
        test_canonical_pack_and_verify()
        test_crypto_and_tamper_rejection()
        test_mcuboot_envelope()
        test_mode_c_split()
        test_factory_rp2350_and_mklfs()
        test_factory_esp32()
        test_tar_cache_diff_tar_and_auto_delta()
    print("ALL 7 TEST GROUPS PASSED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
