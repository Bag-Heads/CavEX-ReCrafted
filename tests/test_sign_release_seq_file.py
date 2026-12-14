#!/usr/bin/env python3
"""Tests for RELEASE_SEQ auto-loading in tools/sign_update_manifest.py and VERSION=0.1.3."""

from __future__ import annotations

import json
import os
import shutil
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
    hdr = bytearray(256)
    struct.pack_into(">I", hdr, 0x00, 0x100)
    struct.pack_into(">I", hdr, 0x48, 0x80004000)
    struct.pack_into(">I", hdr, 0x90, len(payload_bytes))
    struct.pack_into(">I", hdr, 0xD8, 0x80010000)
    struct.pack_into(">I", hdr, 0xDC, 0x1000)
    struct.pack_into(">I", hdr, 0xE0, 0x80004000)
    return bytes(hdr) + payload_bytes


class TestSignReleaseSeqFile(unittest.TestCase):
    def test_version_conversion_map_and_meta_xml_are_0_1_3(self) -> None:
        ver = (REPO_ROOT / "VERSION").read_text(encoding="utf-8").strip()
        self.assertEqual(ver, "0.1.3")
        conv_map = json.loads(
            (REPO_ROOT / "tools" / "pack_helper" / "conversion_map.json").read_text(encoding="utf-8")
        )
        self.assertEqual(conv_map["release_version"], "0.1.3")
        meta_xml = (REPO_ROOT / "meta.xml").read_text(encoding="utf-8")
        self.assertIn("<version>0.1.3</version>", meta_xml)

    def test_sign_defaults_to_repo_release_seq_file_even_from_other_cwd(self) -> None:
        expected_seq = signer.read_release_seq_file(REPO_ROOT / "RELEASE_SEQ")
        self.assertGreaterEqual(expected_seq, 2)

        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            seed_path = tdp / "test.seed"
            seed = bytes.fromhex(
                "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"
            )
            seed_path.write_text(seed.hex() + "\n", encoding="ascii")
            dol_path = tdp / "boot.dol"
            dol_path.write_bytes(make_synthetic_dol())
            out_path = tdp / "manifest.cwupd"
            pub = signer.ed25519_public_from_seed(seed)

            # Place a decoy RELEASE_SEQ=999 in cwd to prove DEFAULT_RELEASE_SEQ_PATH
            # resolves relative to the repo script, NOT the caller's cwd.
            (tdp / "RELEASE_SEQ").write_text("999\n", encoding="ascii")
            proc = subprocess.run(
                [
                    sys.executable,
                    str(REPO_ROOT / "tools" / "sign_update_manifest.py"),
                    "sign",
                    "--seed",
                    str(seed_path),
                    "--dol",
                    str(dol_path),
                    "--dol-url",
                    "http://updates.example.com/cavex/0.1.3/boot.dol",
                    "--version",
                    "0.1.3",
                    "--changelog",
                    "Release 0.1.3",
                    "--out",
                    str(out_path),
                ],
                cwd=str(tdp),
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, msg=proc.stderr)
            obj = signer.verify_signed_envelope(out_path.read_bytes(), pub, dol_path=dol_path)
            self.assertEqual(obj["version"], "0.1.3")
            self.assertEqual(obj["release_seq"], expected_seq)

            # Explicit --release-seq overrides repo-root RELEASE_SEQ.
            out_override = tdp / "manifest_override.cwupd"
            rc = signer.main(
                [
                    "sign",
                    "--seed",
                    str(seed_path),
                    "--dol",
                    str(dol_path),
                    "--dol-url",
                    "http://updates.example.com/cavex/0.1.3/boot.dol",
                    "--version",
                    "0.1.3",
                    "--release-seq",
                    "77",
                    "--changelog",
                    "Explicit override",
                    "--out",
                    str(out_override),
                ]
            )
            self.assertEqual(rc, 0)
            obj_ovr = signer.verify_signed_envelope(out_override.read_bytes(), pub)
            self.assertEqual(obj_ovr["release_seq"], 77)

    def test_sign_with_custom_release_seq_file_and_fail_closed_cli(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            seed_path = tdp / "test.seed"
            seed = bytes.fromhex(
                "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb"
            )
            seed_path.write_text(seed.hex() + "\n", encoding="ascii")
            dol_path = tdp / "boot.dol"
            dol_path.write_bytes(make_synthetic_dol())
            pub = signer.ed25519_public_from_seed(seed)

            for raw, expected in [("42\n", 42), ("9007199254740991\n", 9007199254740991)]:
                seq_file = tdp / f"seq_{expected}.txt"
                seq_file.write_text(raw, encoding="ascii")
                out_path = tdp / f"manifest_{expected}.cwupd"
                rc = signer.main(
                    [
                        "sign",
                        "--seed",
                        str(seed_path),
                        "--dol",
                        str(dol_path),
                        "--dol-url",
                        "http://updates.example.com/cavex/0.1.3/boot.dol",
                        "--version",
                        "0.1.3",
                        "--release-seq-file",
                        str(seq_file),
                        "--changelog",
                        "Custom seq file",
                        "--out",
                        str(out_path),
                    ]
                )
                self.assertEqual(rc, 0)
                obj = signer.verify_signed_envelope(out_path.read_bytes(), pub)
                self.assertEqual(obj["release_seq"], expected)

            # --release-seq-file "" and whitespace-only must FAIL CLOSED (never fall back!).
            for empty_arg in ("", "   "):
                out_bad = tdp / "bad_empty_seq_file.cwupd"
                rc = signer.main(
                    [
                        "sign",
                        "--seed",
                        str(seed_path),
                        "--dol",
                        str(dol_path),
                        "--dol-url",
                        "http://updates.example.com/cavex/0.1.3/boot.dol",
                        "--version",
                        "0.1.3",
                        "--release-seq-file",
                        empty_arg,
                        "--changelog",
                        "Empty seq file must fail",
                        "--out",
                        str(out_bad),
                    ]
                )
                self.assertNotEqual(rc, 0, msg=f"--release-seq-file {empty_arg!r} must fail closed")
                self.assertFalse(out_bad.exists())

            # --release-seq 0 and -1 must FAIL CLOSED (never fall back to RELEASE_SEQ!).
            for bad_seq in ("0", "-1"):
                out_bad = tdp / f"bad_seq_{bad_seq}.cwupd"
                rc = signer.main(
                    [
                        "sign",
                        "--seed",
                        str(seed_path),
                        "--dol",
                        str(dol_path),
                        "--dol-url",
                        "http://updates.example.com/cavex/0.1.3/boot.dol",
                        "--version",
                        "0.1.3",
                        "--release-seq",
                        bad_seq,
                        "--changelog",
                        "Invalid explicit seq must fail",
                        "--out",
                        str(out_bad),
                    ]
                )
                self.assertNotEqual(rc, 0, msg=f"--release-seq {bad_seq!r} must fail closed")
                self.assertFalse(out_bad.exists())

            # Passing both --release-seq and --release-seq-file must fail closed via argparse.
            seq_file = tdp / "seq_42.txt"
            proc = subprocess.run(
                [
                    sys.executable,
                    str(REPO_ROOT / "tools" / "sign_update_manifest.py"),
                    "sign",
                    "--seed",
                    str(seed_path),
                    "--dol",
                    str(dol_path),
                    "--dol-url",
                    "http://updates.example.com/cavex/0.1.3/boot.dol",
                    "--version",
                    "0.1.3",
                    "--release-seq",
                    "2",
                    "--release-seq-file",
                    str(seq_file),
                    "--changelog",
                    "Conflict test",
                    "--out",
                    str(tdp / "conflict.cwupd"),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(proc.returncode, 0)

    def test_read_release_seq_file_rejects_bad_inputs(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            # Missing file
            with self.assertRaises(ValueError):
                signer.read_release_seq_file(tdp / "does_not_exist")
            # Directory (not a regular file)
            with self.assertRaises(ValueError):
                signer.read_release_seq_file(tdp)

            bad_cases = [
                b"",
                b"   \n",
                b"0\n",
                b"-1\n",
                b"02\n",
                b"\x0b2\n",
                b"\x0c2\n",
                b"9007199254740992\n",  # 2^53 (overflows safe JSON int)
                b"2abc\n",
                b"2\n3\n",
                b"\xff\xfe",
                b"1" * 65,
            ]
            for idx, payload in enumerate(bad_cases):
                p = tdp / f"bad_{idx}"
                p.write_bytes(payload)
                with self.assertRaises(ValueError, msg=f"bad payload {payload!r} must fail"):
                    signer.read_release_seq_file(p)

    def test_makefile_cmake_and_signer_agree_on_release_meta_fixtures(self) -> None:
        """Code Review 2026-12-11 finding 5: Makefile, CMake, and signer must
        apply identical strict validation without deleting internal whitespace."""
        sh_reader = REPO_ROOT / "tools" / "read_release_meta.sh"
        cmake_reader = REPO_ROOT / "cmake" / "read_release_meta.cmake"
        self.assertTrue(sh_reader.is_file(), "tools/read_release_meta.sh missing")
        self.assertTrue(cmake_reader.is_file(), "cmake/read_release_meta.cmake missing")

        if os.name == "nt" and Path("C:/msys64/usr/bin/bash.exe").is_file():
            bash_bin = "C:/msys64/usr/bin/bash.exe"
        else:
            bash_bin = shutil.which("bash")
        if os.name == "nt" and Path("C:/msys64/ucrt64/bin/cmake.exe").is_file():
            cmake_bin = "C:/msys64/ucrt64/bin/cmake.exe"
        else:
            cmake_bin = shutil.which("cmake")
        self.assertIsNotNone(bash_bin, "bash not found for Makefile/shell reader test")
        self.assertIsNotNone(cmake_bin, "cmake not found for CMake reader test")

        def to_posix(p: Path) -> str:
            s = str(p.resolve()).replace("\\", "/")
            if os.name == "nt" and len(s) >= 2 and s[1] == ":":
                return f"/{s[0].lower()}{s[2:]}"
            return s

        seq_good = [
            (b"2", "2"),
            (b"2\n", "2"),
            (b"2\r\n", "2"),
            (b"  42 \t\r\n", "42"),
            (b"9007199254740991\n", "9007199254740991"),
        ]
        seq_bad = [
            b"",
            b"   \n",
            b"0\n",
            b"-1\n",
            b"02\n",
            b"\x0b2\n",
            b"\x0c2\n",
            b"9007199254740992\n",
            b"2abc\n",
            b"2\n3\n",
            b"2\r\n3\r\n",
            b"2 3\n",
            b"2\t3\n",
            b"2\r3\n",
            b"2\x00\n",
            b"\xff\xfe",
            b"1" * 65,
        ]
        ver_good = [
            (b"0.1.3", "0.1.3"),
            (b"0.1.3\n", "0.1.3"),
            (b"0.1.3\r\n", "0.1.3"),
            (b" 0.1.3-rc.1+build.2 \t\r\n", "0.1.3-rc.1+build.2"),
        ]
        ver_bad = [
            b"",
            b"   \n",
            b"0.1.\n3\n",
            b"0.1. 3\n",
            b"0.1.3\n0.1.4\n",
            b"0.1.3\r\n0.1.4\r\n",
            b"\x0b0.1.3\n",
            b"\x0c0.1.3\n",
            b"0.1.3\x00\n",
            b"v0.1.3\n",
            b"\xff\xfe",
            b"0." + b"1" * 65,
        ]

        # Extract the real Makefile metadata-validation block (lines defining
        # CW_APP_VERSION and CW_APP_RELEASE_SEQ) into a self-contained probe
        # makefile so we exercise the exact Makefile expressions without
        # requiring devkitPPC env vars.
        mf_lines = (REPO_ROOT / "Makefile").read_text(encoding="utf-8").splitlines()
        start_idx = next(i for i, l in enumerate(mf_lines) if l.startswith("CW_MAKEFILE_DIR"))
        end_idx = next(
            i
            for i in range(start_idx, len(mf_lines))
            if mf_lines[i].strip() == "export CW_APP_RELEASE_SEQ"
        ) + 1
        mf_snippet = "\n".join(mf_lines[start_idx:end_idx]) + (
            "\n.PHONY: show\nshow:\n\t@printf 'V=%s S=%s\\n' '$(CW_APP_VERSION)' '$(CW_APP_RELEASE_SEQ)'\n"
        )

        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            (tdp / "tools").mkdir()
            shutil.copy2(sh_reader, tdp / "tools" / "read_release_meta.sh")
            probe_mk = tdp / "Makefile"
            probe_mk.write_text(mf_snippet, encoding="utf-8", newline="\n")

            # Materialize all fixtures once so Python, sh, Makefile, and CMake
            # can validate the exact same files quickly in batch.
            seq_good_files: list[tuple[Path, str, bytes]] = []
            for idx, (payload, expected) in enumerate(seq_good):
                f = tdp / f"seq_good_{idx}"
                f.write_bytes(payload)
                seq_good_files.append((f, expected, payload))
                self.assertEqual(str(signer.read_release_seq_file(f)), expected)

            seq_bad_files: list[tuple[Path, bytes]] = []
            for idx, payload in enumerate(seq_bad):
                f = tdp / f"seq_bad_{idx}"
                f.write_bytes(payload)
                seq_bad_files.append((f, payload))
                with self.assertRaises(ValueError, msg=f"signer seq bad {payload!r}"):
                    signer.read_release_seq_file(f)

            ver_good_files: list[tuple[Path, str, bytes]] = []
            for idx, (payload, expected) in enumerate(ver_good):
                f = tdp / f"ver_good_{idx}"
                f.write_bytes(payload)
                ver_good_files.append((f, expected, payload))

            ver_bad_files: list[tuple[Path, bytes]] = []
            for idx, payload in enumerate(ver_bad):
                f = tdp / f"ver_bad_{idx}"
                f.write_bytes(payload)
                ver_bad_files.append((f, payload))

            # Batch-run tools/read_release_meta.sh + real Makefile snippet in ONE
            # bash invocation (avoids spawning MSYS2 80+ times).
            tdp_posix = to_posix(tdp)
            sh_posix = to_posix(sh_reader)
            script_lines = [
                "set -u",
                'export PATH="/usr/bin:/bin:$PATH"',
                "unset CW_APP_VERSION CW_APP_RELEASE_SEQ",
                f"cd '{tdp_posix}'",
                "fail=0",
            ]
            for f, expected, payload in seq_good_files:
                fp = to_posix(f)
                script_lines.append(
                    f"out=$(sh '{sh_posix}' release_seq '{fp}') || {{ echo 'FAIL sh seq good {f.name}'; fail=1; }}"
                )
                script_lines.append(
                    f"[ \"$out\" = '{expected}' ] || {{ echo \"FAIL sh seq good {f.name}: got '$out'\"; fail=1; }}"
                )
                script_lines.append(
                    f"printf '0.1.3\\n' > VERSION && cp '{fp}' RELEASE_SEQ && out=$(make -s -f Makefile show) && [ \"$out\" = 'V=0.1.3 S={expected}' ] || {{ echo \"FAIL make seq good {f.name}: got '$out'\"; fail=1; }}"
                )
            for f, payload in seq_bad_files:
                fp = to_posix(f)
                script_lines.append(
                    f"if out=$(sh '{sh_posix}' release_seq '{fp}' 2>/dev/null); then echo \"FAIL sh seq bad {f.name}: accepted '$out'\"; fail=1; fi"
                )
                script_lines.append(
                    f"printf '0.1.3\\n' > VERSION && cp '{fp}' RELEASE_SEQ && if out=$(make -s -f Makefile show 2>/dev/null); then echo \"FAIL make seq bad {f.name}: accepted '$out'\"; fail=1; fi"
                )
            for f, expected, payload in ver_good_files:
                fp = to_posix(f)
                script_lines.append(
                    f"out=$(sh '{sh_posix}' version '{fp}') || {{ echo 'FAIL sh ver good {f.name}'; fail=1; }}"
                )
                script_lines.append(
                    f"[ \"$out\" = '{expected}' ] || {{ echo \"FAIL sh ver good {f.name}: got '$out'\"; fail=1; }}"
                )
                script_lines.append(
                    f"cp '{fp}' VERSION && printf '2\\n' > RELEASE_SEQ && out=$(make -s -f Makefile show) && [ \"$out\" = 'V={expected} S=2' ] || {{ echo \"FAIL make ver good {f.name}: got '$out'\"; fail=1; }}"
                )
            for f, payload in ver_bad_files:
                fp = to_posix(f)
                script_lines.append(
                    f"if out=$(sh '{sh_posix}' version '{fp}' 2>/dev/null); then echo \"FAIL sh ver bad {f.name}: accepted '$out'\"; fail=1; fi"
                )
                script_lines.append(
                    f"cp '{fp}' VERSION && printf '2\\n' > RELEASE_SEQ && if out=$(make -s -f Makefile show 2>/dev/null); then echo \"FAIL make ver bad {f.name}: accepted '$out'\"; fail=1; fi"
                )
            for mode in ("version", "release_seq"):
                script_lines.append(
                    f"if sh '{sh_posix}' {mode} '{tdp_posix}/missing' >/dev/null 2>&1; then echo 'FAIL sh missing {mode}'; fail=1; fi"
                )
                script_lines.append(
                    f"if sh '{sh_posix}' {mode} '{tdp_posix}' >/dev/null 2>&1; then echo 'FAIL sh dir {mode}'; fail=1; fi"
                )
            # Valid/invalid CLI & env overrides and shell-quote / Make-expansion
            # injection on overrides must behave identically across GNU Make 4.3
            # and 4.4+ without relying on Make 4.4 export-to-$(shell).
            script_lines.append(
                "printf '0.1.3\\n' > VERSION && printf '2\\n' > RELEASE_SEQ && "
                "out=$(env -u CW_APP_VERSION -u CW_APP_RELEASE_SEQ make -s -f Makefile show) && "
                "[ \"$out\" = 'V=0.1.3 S=2' ] || { echo \"FAIL make clean-env default: got '$out'\"; fail=1; }"
            )
            script_lines.append(
                "out=$(CW_APP_VERSION='0.2.0-rc.1' CW_APP_RELEASE_SEQ='7' make -s -f Makefile show) && "
                "[ \"$out\" = 'V=0.2.0-rc.1 S=7' ] || { echo \"FAIL make env override: got '$out'\"; fail=1; }"
            )
            script_lines.append(
                "out=$(env -u CW_APP_VERSION -u CW_APP_RELEASE_SEQ make -s -f Makefile show CW_APP_VERSION=0.2.1 CW_APP_RELEASE_SEQ=9) && "
                "[ \"$out\" = 'V=0.2.1 S=9' ] || { echo \"FAIL make CLI override: got '$out'\"; fail=1; }"
            )
            script_lines.append(
                "if out=$(env -u CW_APP_VERSION -u CW_APP_RELEASE_SEQ make -s -f Makefile show CW_APP_RELEASE_SEQ='2 3' 2>&1); then echo \"FAIL make CLI bad seq accepted: $out\"; fail=1; fi && "
                "if out=$(env -u CW_APP_VERSION -u CW_APP_RELEASE_SEQ make -s -f Makefile show CW_APP_RELEASE_SEQ='' 2>&1); then echo \"FAIL make CLI empty seq accepted: $out\"; fail=1; fi && "
                "if out=$(env -u CW_APP_VERSION -u CW_APP_RELEASE_SEQ make -s -f Makefile show CW_APP_VERSION='0.1. 3' 2>&1); then echo \"FAIL make CLI bad ver accepted: $out\"; fail=1; fi && "
                "if out=$(env -u CW_APP_VERSION -u CW_APP_RELEASE_SEQ make -s -f Makefile show CW_APP_VERSION='' 2>&1); then echo \"FAIL make CLI empty ver accepted: $out\"; fail=1; fi"
            )
            script_lines.append(
                "rm -f injected_marker && "
                "inj=\"'; touch injected_marker; printf ok #\" && "
                "inj_mk='$(shell touch injected_marker)ok' && "
                "if out=$(CW_APP_RELEASE_SEQ=\"$inj\" make -s -f Makefile show 2>&1); then echo \"FAIL make seq env injection accepted: $out\"; fail=1; fi && "
                "[ ! -e injected_marker ] || { echo 'FAIL make seq env injection executed!'; fail=1; } && "
                "if out=$(CW_APP_VERSION=\"$inj\" make -s -f Makefile show 2>&1); then echo \"FAIL make ver env injection accepted: $out\"; fail=1; fi && "
                "[ ! -e injected_marker ] || { echo 'FAIL make ver env injection executed!'; fail=1; } && "
                "if out=$(env -u CW_APP_VERSION -u CW_APP_RELEASE_SEQ make -s -f Makefile show CW_APP_RELEASE_SEQ=\"$inj\" 2>&1); then echo \"FAIL make seq CLI injection accepted: $out\"; fail=1; fi && "
                "[ ! -e injected_marker ] || { echo 'FAIL make seq CLI injection executed!'; fail=1; } && "
                "if out=$(CW_APP_RELEASE_SEQ=\"$inj_mk\" make -s -f Makefile show 2>&1); then echo \"FAIL make seq Make-expansion injection accepted: $out\"; fail=1; fi && "
                "[ ! -e injected_marker ] || { echo 'FAIL make seq Make-expansion injection executed!'; fail=1; } && "
                "if out=$(CW_APP_VERSION=\"$inj_mk\" make -s -f Makefile show 2>&1); then echo \"FAIL make ver Make-expansion injection accepted: $out\"; fail=1; fi && "
                "[ ! -e injected_marker ] || { echo 'FAIL make ver Make-expansion injection executed!'; fail=1; } && "
                "if out=$(env -u CW_APP_VERSION -u CW_APP_RELEASE_SEQ make -s -f Makefile show CW_APP_RELEASE_SEQ=\"$inj_mk\" 2>&1); then echo \"FAIL make seq CLI Make-expansion accepted: $out\"; fail=1; fi && "
                "[ ! -e injected_marker ] || { echo 'FAIL make seq CLI Make-expansion executed!'; fail=1; } && "
                "if out=$(env -u CW_APP_VERSION -u CW_APP_RELEASE_SEQ make -s -f Makefile show CW_APP_VERSION=\"$inj_mk\" 2>&1); then echo \"FAIL make ver CLI Make-expansion accepted: $out\"; fail=1; fi && "
                "[ ! -e injected_marker ] || { echo 'FAIL make ver CLI Make-expansion executed!'; fail=1; } && "
                "nl_seq=$(printf '2\\n3') && "
                "nl_ver=$(printf '0.1.\\n3') && "
                "nl_inj=$(printf '0.1.3-a\\ntouch injected_marker\\n-b') && "
                "if out=$(CW_APP_RELEASE_SEQ=\"$nl_seq\" make -s -f Makefile show 2>&1); then echo \"FAIL make seq newline split accepted: $out\"; fail=1; fi && "
                "if out=$(env -u CW_APP_VERSION -u CW_APP_RELEASE_SEQ make -s -f Makefile show CW_APP_RELEASE_SEQ=\"$nl_seq\" 2>&1); then echo \"FAIL make seq CLI newline split accepted: $out\"; fail=1; fi && "
                "if out=$(CW_APP_VERSION=\"$nl_ver\" make -s -f Makefile show 2>&1); then echo \"FAIL make ver newline split accepted: $out\"; fail=1; fi && "
                "if out=$(env -u CW_APP_VERSION -u CW_APP_RELEASE_SEQ make -s -f Makefile show CW_APP_VERSION=\"$nl_ver\" 2>&1); then echo \"FAIL make ver CLI newline split accepted: $out\"; fail=1; fi && "
                "if out=$(CW_APP_VERSION=\"$nl_inj\" make -s -f Makefile show 2>&1); then echo \"FAIL make ver newline injection accepted: $out\"; fail=1; fi && "
                "[ ! -e injected_marker ] || { echo 'FAIL make ver newline injection executed!'; fail=1; } && "
                "if out=$(env -u CW_APP_VERSION -u CW_APP_RELEASE_SEQ make -s -f Makefile show CW_APP_VERSION=\"$nl_inj\" 2>&1); then echo \"FAIL make ver CLI newline injection accepted: $out\"; fail=1; fi && "
                "[ ! -e injected_marker ] || { echo 'FAIL make ver CLI newline injection executed!'; fail=1; }"
            )
            script_lines.append("exit $fail")
            batch_sh = tdp / "run_batch.sh"
            batch_sh.write_text("\n".join(script_lines) + "\n", encoding="utf-8", newline="\n")
            r_batch = subprocess.run(
                [bash_bin, str(batch_sh)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(
                r_batch.returncode,
                0,
                msg=f"sh/Makefile release-meta batch failed:\n{r_batch.stdout}\n{r_batch.stderr}",
            )

            # Validate cmake/read_release_meta.cmake on all good & bad fixtures
            def run_cmake_reader(mode: str, path: Path) -> subprocess.CompletedProcess:
                return subprocess.run(
                    [
                        cmake_bin,
                        f"-DCW_META_MODE={mode}",
                        f"-DCW_META_FILE={str(path)}",
                        "-P",
                        str(cmake_reader),
                    ],
                    capture_output=True,
                    text=True,
                    check=False,
                )

            for f, expected, payload in seq_good_files:
                r_cm = run_cmake_reader("release_seq", f)
                self.assertEqual(r_cm.returncode, 0, msg=f"cmake seq good {payload!r}: {r_cm.stderr}")
                self.assertIn(f"CW_META_VALUE={expected}", r_cm.stdout)
            for f, payload in seq_bad_files:
                r_cm = run_cmake_reader("release_seq", f)
                self.assertNotEqual(r_cm.returncode, 0, msg=f"cmake seq bad {payload!r} must fail")
            for f, expected, payload in ver_good_files:
                r_cm = run_cmake_reader("version", f)
                self.assertEqual(r_cm.returncode, 0, msg=f"cmake ver good {payload!r}: {r_cm.stderr}")
                self.assertIn(f"CW_META_VALUE={expected}", r_cm.stdout)
            for f, payload in ver_bad_files:
                r_cm = run_cmake_reader("version", f)
                self.assertNotEqual(r_cm.returncode, 0, msg=f"cmake ver bad {payload!r} must fail")
            for mode in ("version", "release_seq"):
                self.assertNotEqual(run_cmake_reader(mode, tdp / "missing").returncode, 0)
                self.assertNotEqual(run_cmake_reader(mode, tdp).returncode, 0)


if __name__ == "__main__":
    unittest.main()
