#!/usr/bin/env python3
"""RED->GREEN regression test for Makefile `dev:` target under CW_DEV=1.
Verifies `make -n CW_DEV=1 dev` (with CW_TEST_PROFILES unset/0/1) never
double-prefixes BUILD into `build-dev-dev`. Uses a temporary stub DEVKITPPC
and MAKE=echo so the test runs fast and portably on Windows and Linux CI."""

from __future__ import annotations

import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent


def _find_make() -> str:
    for cand in (
        r"C:\devkitPro\msys2\usr\bin\make.exe",
        r"C:\msys64\usr\bin\make.exe",
        shutil.which("make"),
    ):
        if cand and Path(cand).is_file():
            return str(cand)
    return "make"


class MakefileDevTargetTests(unittest.TestCase):
    def setUp(self):
        self._td = tempfile.TemporaryDirectory(prefix="cw-mk-dev-")
        self.stub = Path(self._td.name)
        # Minimal stub wii_rules + dummy libogc.a for dry-run `make -n` only.
        (self.stub / "wii_rules").write_text(
            "export LIBOGC_LIB := " + self.stub.as_posix() + "\n",
            encoding="utf-8",
        )
        (self.stub / "libogc.a").write_bytes(b"")

    def tearDown(self):
        self._td.cleanup()

    def _dry_run_dev(self, extra_vars: list[str]) -> str:
        make_exe = _find_make()
        stub_posix = self.stub.as_posix()
        cmd = [
            make_exe,
            "-n",
            "MAKE=echo",
            f"DEVKITPPC={stub_posix}",
            f"LIBOGC_LIB={stub_posix}",
            *extra_vars,
            "dev",
        ]
        env = os.environ.copy()
        env.pop("CW_DEV", None)
        env.pop("CW_TEST_PROFILES", None)
        env["DEVKITPPC"] = stub_posix
        make_dir = str(Path(make_exe).parent)
        env["PATH"] = make_dir + os.pathsep + env.get("PATH", "")
        proc = subprocess.run(
            cmd,
            cwd=REPO_ROOT,
            env=env,
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(
            proc.returncode,
            0,
            f"make -n failed (rc={proc.returncode}):\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}",
        )
        return proc.stdout

    def test_cw_dev_1_dev_does_not_double_prefix(self):
        cases = [
            (["CW_DEV=1"], "CW_DEV=1 build-dev"),
            (["CW_DEV=1", "CW_TEST_PROFILES=0"], "CW_DEV=1 build-dev-ship"),
            (["CW_DEV=1", "CW_TEST_PROFILES=1"], "CW_DEV=1 build-dev-testprof"),
            ([], "CW_DEV=1 build-dev"),
            (["CW_TEST_PROFILES=0"], "CW_DEV=1 build-dev-ship"),
            (["CW_TEST_PROFILES=1"], "CW_DEV=1 build-dev-testprof"),
        ]
        for extra_vars, expected_target in cases:
            with self.subTest(extra_vars=extra_vars):
                out = self._dry_run_dev(extra_vars)
                self.assertNotIn("build-dev-dev", out, f"double-prefixed BUILD in:\n{out}")
                self.assertIn(expected_target, out, f"missing {expected_target!r} in:\n{out}")


if __name__ == "__main__":
    unittest.main()
