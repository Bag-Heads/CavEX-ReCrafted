#!/usr/bin/env python3
"""Unit tests for tools/sign_update_manifest.py (RFC 8032 KATs, guards, sign/verify)."""

from __future__ import annotations

import hashlib
import json
import os
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(os.environ.get("CW_SOURCE_DIR", "") or Path(__file__).resolve().parent.parent)
sys.path.insert(0, str(REPO_ROOT / "tools"))

import sign_update_manifest as signer  # noqa: E402


def make_synthetic_dol(payload_bytes: bytes = b"\x4e\x80\x00\x20" * 64) -> bytes:
    """Build a minimal valid big-endian Wii DOL binary."""
    hdr = bytearray(256)
    struct.pack_into(">I", hdr, 0x00, 0x100)            # text0 file offset
    struct.pack_into(">I", hdr, 0x48, 0x80004000)       # text0 RAM addr (MEM1)
    struct.pack_into(">I", hdr, 0x90, len(payload_bytes))  # text0 size
    struct.pack_into(">I", hdr, 0xD8, 0x80010000)       # bss addr
    struct.pack_into(">I", hdr, 0xDC, 0x1000)           # bss size
    struct.pack_into(">I", hdr, 0xE0, 0x80004000)       # entry point
    return bytes(hdr) + payload_bytes


def sign_raw_json(seed: bytes, json_bytes: bytes) -> bytes:
    sig = signer.ed25519_sign(seed, signer.UPDATE_MANIFEST_DOMAIN_PREFIX + json_bytes)
    return signer.UPDATE_MANIFEST_HEADER_PREFIX + sig.hex().encode("ascii") + b"\n" + json_bytes


class TestSignUpdateManifest(unittest.TestCase):
    def test_rfc8032_kats(self) -> None:
        # RFC 8032 §7.1 Test 1 (empty), Test 2 (1 byte), Test 3 (2 bytes)
        vectors = [
            (
                "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
                "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
                b"",
                "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
                "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
            ),
            (
                "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
                "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
                b"\x72",
                "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
                "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00",
            ),
            (
                "c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
                "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
                b"\xaf\x82",
                "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac"
                "18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a",
            ),
        ]
        for seed_hex, pub_hex, msg, sig_hex in vectors:
            seed = bytes.fromhex(seed_hex)
            pub = signer.ed25519_public_from_seed(seed)
            self.assertEqual(pub.hex(), pub_hex)
            sig = signer.ed25519_sign(seed, msg)
            self.assertEqual(sig.hex(), sig_hex)
            self.assertTrue(signer.ed25519_verify(sig, msg, pub))
            bad_sig = bytes([sig[0] ^ 1]) + sig[1:]
            self.assertFalse(signer.ed25519_verify(bad_sig, msg, pub))
            self.assertFalse(signer.ed25519_verify(sig, msg + b"x", pub))

    def test_rejects_zero_and_torsion_pubkeys(self) -> None:
        self.assertFalse(signer.ed25519_pubkey_is_safe(b"\x00" * 32))
        self.assertFalse(signer.ed25519_pubkey_is_safe(signer.ZERO_SEED_PUBKEY))
        torsion_hexes = [
            "0100000000000000000000000000000000000000000000000000000000000000",
            "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
            "0000000000000000000000000000000000000000000000000000000000000000",
            "0000000000000000000000000000000000000000000000000000000000000080",
            "c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac037a",
            "c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac03fa",
            "26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc05",
            "26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc85",
        ]
        for h in torsion_hexes:
            self.assertFalse(
                signer.ed25519_pubkey_is_safe(bytes.fromhex(h)),
                f"torsion key {h} must be rejected",
            )

    def test_keygen_guards_permissions_force_and_pubkey_cli(self) -> None:
        in_repo_path = REPO_ROOT / "tmp_should_not_create_seed.key"
        proc = subprocess.run(
            [
                sys.executable,
                str(REPO_ROOT / "tools" / "sign_update_manifest.py"),
                "keygen",
                "--out-seed",
                str(in_repo_path),
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertNotEqual(proc.returncode, 0)
        self.assertFalse(in_repo_path.exists())

        with tempfile.TemporaryDirectory() as td:
            seed_path = Path(td) / "release.seed"
            pub_path = Path(td) / "release.pub"
            proc = subprocess.run(
                [
                    sys.executable,
                    str(REPO_ROOT / "tools" / "sign_update_manifest.py"),
                    "keygen",
                    "--out-seed",
                    str(seed_path),
                    "--out-pubkey",
                    str(pub_path),
                ],
                capture_output=True,
                text=True,
                check=True,
            )
            seed_hex = seed_path.read_text(encoding="ascii").strip()
            pub_hex = pub_path.read_text(encoding="ascii").strip()
            self.assertEqual(len(seed_hex), 64)
            self.assertEqual(len(pub_hex), 64)
            # Private seed MUST NEVER appear in stdout or stderr!
            self.assertNotIn(seed_hex, proc.stdout)
            self.assertNotIn(seed_hex, proc.stderr)
            self.assertIn(pub_hex, proc.stdout)

            # Verify restrictive permissions were applied.
            if os.name == "nt":
                acl = subprocess.run(
                    ["icacls", str(seed_path)],
                    capture_output=True,
                    text=True,
                    check=True,
                )
                self.assertIn("(R,W)", acl.stdout)
                self.assertNotIn("Everyone", acl.stdout)
            else:
                self.assertEqual(stat.S_IMODE(seed_path.stat().st_mode), 0o600)

            # Refuses overwrite without --force.
            proc_no_force = subprocess.run(
                [
                    sys.executable,
                    str(REPO_ROOT / "tools" / "sign_update_manifest.py"),
                    "keygen",
                    "--out-seed",
                    str(seed_path),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(proc_no_force.returncode, 0)
            self.assertEqual(seed_path.read_text(encoding="ascii").strip(), seed_hex)

            # Succeeds with --force and writes a new seed without leaking it.
            proc_force = subprocess.run(
                [
                    sys.executable,
                    str(REPO_ROOT / "tools" / "sign_update_manifest.py"),
                    "keygen",
                    "--out-seed",
                    str(seed_path),
                    "--out-pubkey",
                    str(pub_path),
                    "--force",
                ],
                capture_output=True,
                text=True,
                check=True,
            )
            seed_hex_2 = seed_path.read_text(encoding="ascii").strip()
            pub_hex_2 = pub_path.read_text(encoding="ascii").strip()
            self.assertNotEqual(seed_hex_2, seed_hex)
            self.assertNotIn(seed_hex_2, proc_force.stdout)
            self.assertNotIn(seed_hex_2, proc_force.stderr)

            # `pubkey` CLI prints pubkey (hex & C array) and never prints seed.
            pk_hex_proc = subprocess.run(
                [
                    sys.executable,
                    str(REPO_ROOT / "tools" / "sign_update_manifest.py"),
                    "pubkey",
                    "--seed",
                    str(seed_path),
                ],
                capture_output=True,
                text=True,
                check=True,
            )
            self.assertEqual(pk_hex_proc.stdout.strip(), pub_hex_2)
            self.assertNotIn(seed_hex_2, pk_hex_proc.stdout)
            self.assertNotIn(seed_hex_2, pk_hex_proc.stderr)

            pk_c_proc = subprocess.run(
                [
                    sys.executable,
                    str(REPO_ROOT / "tools" / "sign_update_manifest.py"),
                    "pubkey",
                    "--seed",
                    str(seed_path),
                    "--c-array",
                ],
                capture_output=True,
                text=True,
                check=True,
            )
            self.assertIn("0x", pk_c_proc.stdout)
            self.assertNotIn(seed_hex_2, pk_c_proc.stdout)

    def test_sign_and_verify_roundtrip_and_rejections(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            seed_path = tdp / "test.seed"
            seed = bytes.fromhex(
                "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"
            )
            seed_path.write_text(seed.hex() + "\n", encoding="ascii")

            dol_path = tdp / "boot.dol"
            dol_path.write_bytes(make_synthetic_dol())
            meta_path = tdp / "meta.xml"
            meta_path.write_text("<app><version>0.1.2.1</version></app>\n", encoding="utf-8")
            out_path = tdp / "manifest.cwupd"

            rc = signer.main(
                [
                    "sign",
                    "--seed",
                    str(seed_path),
                    "--dol",
                    str(dol_path),
                    "--dol-url",
                    "http://updates.example.com/cavex/0.1.2.1/boot.dol",
                    "--meta-xml",
                    str(meta_path),
                    "--meta-xml-url",
                    "http://updates.example.com/cavex/0.1.2.1/meta.xml",
                    "--version",
                    "0.1.2.1",
                    "--release-seq",
                    "2",
                    "--changelog",
                    "Fix split-screen combat in the Nether",
                    "--changelog",
                    "Add signed Ed25519 updater",
                    "--min-asset-schema",
                    "1",
                    "--out",
                    str(out_path),
                ]
            )
            self.assertEqual(rc, 0)
            env = out_path.read_bytes()
            self.assertTrue(env.startswith(b"CWUPD1 "))
            self.assertEqual(env[135:136], b"\n")

            pub = signer.ed25519_public_from_seed(seed)
            pub_hex = pub.hex()
            self.assertEqual(
                signer.main(
                    [
                        "verify",
                        "--manifest",
                        str(out_path),
                        "--pubkey-hex",
                        pub_hex,
                        "--dol",
                        str(dol_path),
                        "--meta-xml",
                        str(meta_path),
                        "--current-version",
                        "0.1.2-rc1+wii",
                        "--current-release-seq",
                        "1",
                    ]
                ),
                0,
            )

            # Verify --from-source CLI path (including ignoring commented-out decoy!).
            c_src = tdp / "fake_update_check_net.c"
            c_src.write_text(
                "/* static const uint8_t s_release_ed25519_pubkey[32] = {0}; */\n"
                "// static const uint8_t s_release_ed25519_pubkey[32] = {0};\n"
                "static const uint8_t s_release_ed25519_pubkey[32] = "
                + signer.format_c_pubkey_array(pub)
                + ";\n",
                encoding="utf-8",
            )
            self.assertEqual(
                signer.main(
                    [
                        "verify",
                        "--manifest",
                        str(out_path),
                        "--from-source",
                        str(c_src),
                    ]
                ),
                0,
            )

            # Mutually exclusive key flags rejected by argparse.
            proc_conflict = subprocess.run(
                [
                    sys.executable,
                    str(REPO_ROOT / "tools" / "sign_update_manifest.py"),
                    "verify",
                    "--manifest",
                    str(out_path),
                    "--pubkey-hex",
                    pub_hex,
                    "--from-source",
                    str(c_src),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(proc_conflict.returncode, 0)

            # Anti-replay rejection (seq == current)
            self.assertNotEqual(
                signer.main(
                    [
                        "verify",
                        "--manifest",
                        str(out_path),
                        "--pubkey-hex",
                        pub_hex,
                        "--current-release-seq",
                        "2",
                    ]
                ),
                0,
            )

            # Non-newer version rejection
            self.assertNotEqual(
                signer.main(
                    [
                        "verify",
                        "--manifest",
                        str(out_path),
                        "--pubkey-hex",
                        pub_hex,
                        "--current-version",
                        "0.1.2.1",
                    ]
                ),
                0,
            )

            # Tampered JSON byte rejected before parse
            tampered = tdp / "tampered.cwupd"
            tampered.write_bytes(env[:-2] + bytes([env[-2] ^ 1]) + env[-1:])
            self.assertNotEqual(
                signer.main(
                    [
                        "verify",
                        "--manifest",
                        str(tampered),
                        "--pubkey-hex",
                        pub_hex,
                    ]
                ),
                0,
            )

            # Reject HTTPS URL
            self.assertNotEqual(
                signer.main(
                    [
                        "sign",
                        "--seed",
                        str(seed_path),
                        "--dol",
                        str(dol_path),
                        "--dol-url",
                        "https://github.com/example/boot.dol",
                        "--version",
                        "0.1.2.1",
                        "--release-seq",
                        "2",
                        "--changelog",
                        "Valid line",
                        "--out",
                        str(tdp / "bad_https.cwupd"),
                    ]
                ),
                0,
            )

            # Reject 255-byte ?query URL (becomes 256 bytes after C prepends '/')
            self.assertNotEqual(
                signer.main(
                    [
                        "sign",
                        "--seed",
                        str(seed_path),
                        "--dol",
                        str(dol_path),
                        "--dol-url",
                        "http://example.com?" + ("a" * 254),
                        "--version",
                        "0.1.2.1",
                        "--release-seq",
                        "2",
                        "--changelog",
                        "Valid line",
                        "--out",
                        str(tdp / "bad_query_len.cwupd"),
                    ]
                ),
                0,
            )

            # Reject Beta colour code / non-ASCII / control chars in changelog
            for bad_line in ("\u00a7cRed text", "\u00a0ok", "ok\r\n", "ok\t1"):
                self.assertNotEqual(
                    signer.main(
                        [
                            "sign",
                            "--seed",
                            str(seed_path),
                            "--dol",
                            str(dol_path),
                            "--dol-url",
                            "http://updates.example.com/boot.dol",
                            "--version",
                            "0.1.2.1",
                            "--release-seq",
                            "2",
                            "--changelog",
                            bad_line,
                            "--out",
                            str(tdp / "bad_cl.cwupd"),
                        ]
                    ),
                    0,
                    f"changelog {bad_line!r} must be rejected",
                )

            # Reject invalid non-DOL file (both in sign AND in verify --dol)
            bad_dol = tdp / "not_a_dol.bin"
            bad_dol.write_bytes(b"NOT_A_DOL" * 64)
            self.assertNotEqual(
                signer.main(
                    [
                        "sign",
                        "--seed",
                        str(seed_path),
                        "--dol",
                        str(bad_dol),
                        "--dol-url",
                        "http://updates.example.com/boot.dol",
                        "--version",
                        "0.1.2.1",
                        "--release-seq",
                        "2",
                        "--changelog",
                        "Valid line",
                        "--out",
                        str(tdp / "bad_dol.cwupd"),
                    ]
                ),
                0,
            )

    def test_verify_schema_strictness_matching_c_parser(self) -> None:
        seed = bytes.fromhex(
            "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"
        )
        pub = signer.ed25519_public_from_seed(seed)
        base = {
            "schema_version": 1,
            "release_seq": 2,
            "version": "0.1.2.1",
            "changelog": ["Valid line"],
            "dol_url": "http://updates.example.com/boot.dol",
            "dol_size": 512,
            "dol_sha256": "a" * 64,
        }

        # Invalid min_asset_schema types & ranges must be rejected.
        for bad_mas in (-1, 1.5, "oops", True, 4294967296):
            p = dict(base, min_asset_schema=bad_mas)
            env = sign_raw_json(seed, json.dumps(p).encode("ascii"))
            with self.assertRaises(ValueError, msg=f"min_asset_schema={bad_mas!r}"):
                signer.verify_signed_envelope(env, pub)

        # Invalid manual_update_required types must be rejected.
        for bad_mur in ("yes", 1, 0, []):
            p = dict(base, manual_update_required=bad_mur)
            env = sign_raw_json(seed, json.dumps(p).encode("ascii"))
            with self.assertRaises(ValueError, msg=f"manual_update_required={bad_mur!r}"):
                signer.verify_signed_envelope(env, pub)

        # Non-RFC-8259 JSON NaN/Infinity must be rejected.
        bad_nan = (
            b'{"schema_version":1,"release_seq":2,"version":"0.1.2.1",'
            b'"changelog":["ok"],"dol_url":"http://example.com/b.dol",'
            b'"dol_size":512,"dol_sha256":"' + b"a" * 64 + b'","extra":NaN}'
        )
        with self.assertRaises(ValueError):
            signer.verify_signed_envelope(sign_raw_json(seed, bad_nan), pub)

        # Non-ASCII/vertical-tab whitespace in version must be rejected.
        p_vt = dict(base, version="\u000b0.1.2.1")
        with self.assertRaises(ValueError):
            signer.verify_signed_envelope(
                sign_raw_json(seed, json.dumps(p_vt).encode("ascii")), pub
            )

        # Corrupt DOL matching SHA-256 must STILL be rejected by verify --dol.
        with tempfile.TemporaryDirectory() as td:
            bad_dol = Path(td) / "corrupt.dol"
            bad_bytes = b"NOT_A_DOL" * 64
            bad_dol.write_bytes(bad_bytes)
            p_bad = dict(
                base,
                dol_size=len(bad_bytes),
                dol_sha256=hashlib.sha256(bad_bytes).hexdigest(),
            )
            env = sign_raw_json(seed, json.dumps(p_bad).encode("ascii"))
            with self.assertRaises(ValueError):
                signer.verify_signed_envelope(env, pub, dol_path=bad_dol)

    def test_extract_pubkey_from_c_source_is_valid(self) -> None:
        src = REPO_ROOT / "source" / "network" / "update_check_net.c"
        pub = signer.extract_pubkey_from_c_source(src)
        self.assertEqual(len(pub), 32)
        # Release public key is provisioned and passes all Ed25519 safety checks.
        self.assertNotEqual(pub, b"\x00" * 32)
        self.assertTrue(signer.ed25519_pubkey_is_safe(pub))


if __name__ == "__main__":
    unittest.main()
