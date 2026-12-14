#!/usr/bin/env python3
"""RED->GREEN regression tests for tools/clean_export.py bounded rename retry
(FLAKES.md row 27: transient Windows Defender/indexer WinError 5/32 on rename)."""

from __future__ import annotations

import importlib.util
import json
import os
import subprocess
import tempfile
import types
import unittest
from pathlib import Path
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parent.parent
CLEAN_EXPORT_PATH = REPO_ROOT / "tools" / "clean_export.py"


def _load_clean_export():
    spec = importlib.util.spec_from_file_location("clean_export", CLEAN_EXPORT_PATH)
    mod = importlib.util.module_from_spec(spec)
    assert spec and spec.loader
    spec.loader.exec_module(mod)
    return mod


def _make_win_perm_error(winerror: int, msg: str = "Access is denied") -> PermissionError:
    err = PermissionError(13, msg)
    err.winerror = winerror
    return err


class CleanExportRenameRetryTests(unittest.TestCase):
    def setUp(self):
        self.mod = _load_clean_export()

    def _run_rename_case(self, errors_to_raise: list[BaseException]) -> int:
        real_rename = os.rename
        calls = {"n": 0}

        def flaky_rename(src, dst):
            idx = calls["n"]
            calls["n"] += 1
            if idx < len(errors_to_raise):
                raise errors_to_raise[idx]
            return real_rename(src, dst)

        with tempfile.TemporaryDirectory(prefix="cw-clean-export-retry-") as td:
            src = Path(td) / "export.partial"
            dst = Path(td) / "export"
            src.mkdir()
            (src / "marker.txt").write_text("ok\n", encoding="utf-8")

            with mock.patch.object(self.mod.os, "rename", side_effect=flaky_rename), \
                 mock.patch.object(self.mod.time, "sleep", return_value=None):
                self.mod._rename_with_retry(src, dst)
            self.assertTrue(dst.is_dir())
            self.assertEqual((dst / "marker.txt").read_text(encoding="utf-8"), "ok\n")
            self.assertFalse(src.exists())
        return calls["n"]

    def test_transient_winerror5_succeeds_after_retry(self):
        tries = self._run_rename_case([_make_win_perm_error(5) for _ in range(4)])
        # >= 5 (not == 5) so an extra real host AV/indexer denial never flakes
        # like FLAKES.md row 26.
        self.assertGreaterEqual(tries, 5)

    def test_transient_winerror32_succeeds_after_retry(self):
        tries = self._run_rename_case([_make_win_perm_error(32, "Sharing violation") for _ in range(3)])
        self.assertGreaterEqual(tries, 4)

    def test_non_retryable_error_fails_immediately(self):
        calls = {"n": 0}

        def fail_once(src, dst):
            calls["n"] += 1
            raise _make_win_perm_error(2, "Not transient")

        with tempfile.TemporaryDirectory(prefix="cw-clean-export-noretry-") as td:
            src = Path(td) / "export.partial"
            dst = Path(td) / "export"
            src.mkdir()
            with mock.patch.object(self.mod.os, "rename", side_effect=fail_once), \
                 mock.patch.object(self.mod.time, "sleep", return_value=None):
                with self.assertRaises(PermissionError):
                    self.mod._rename_with_retry(src, dst)
            self.assertEqual(calls["n"], 1)
            self.assertTrue(src.exists())
            self.assertFalse(dst.exists())

    def test_persistent_winerror5_exhausts_bounded_retries(self):
        calls = {"n": 0}

        def always_deny(src, dst):
            calls["n"] += 1
            raise _make_win_perm_error(5)

        with tempfile.TemporaryDirectory(prefix="cw-clean-export-exhaust-") as td:
            src = Path(td) / "export.partial"
            dst = Path(td) / "export"
            src.mkdir()
            with mock.patch.object(self.mod.os, "rename", side_effect=always_deny), \
                 mock.patch.object(self.mod.time, "sleep", return_value=None):
                with self.assertRaises(PermissionError):
                    self.mod._rename_with_retry(src, dst)
            self.assertEqual(calls["n"], 8)
            self.assertTrue(src.exists())
            self.assertFalse(dst.exists())

    def test_export_end_to_end_retries_transient_rename_denial(self):
        """Drive clean_export.export() itself so reverting line 134 to bare
        os.rename(stage, dest) deterministically fails this test."""
        real_rename = os.rename
        calls = {"n": 0}

        def flaky_rename(src, dst):
            idx = calls["n"]
            calls["n"] += 1
            if idx < 2:
                raise _make_win_perm_error(5)
            return real_rename(src, dst)

        with tempfile.TemporaryDirectory(prefix="cw-clean-export-e2e-") as td:
            repo = Path(td) / "src_repo"
            dest = Path(td) / "exported"
            allow_path = Path(td) / "allowlist.json"
            repo.mkdir()
            subprocess.run(["git", "init", "-q"], cwd=repo, check=True)
            subprocess.run(["git", "config", "user.email", "test@example.com"], cwd=repo, check=True)
            subprocess.run(["git", "config", "user.name", "Test"], cwd=repo, check=True)
            (repo / "hello.txt").write_text("clean export\n", encoding="utf-8")
            subprocess.run(["git", "add", "hello.txt"], cwd=repo, check=True)
            subprocess.run(["git", "commit", "-q", "-m", "init"], cwd=repo, check=True)

            allow_path.write_text(
                json.dumps({"include": ["hello.txt"], "exclude": [], "required": ["hello.txt"]}),
                encoding="utf-8",
            )
            args = types.SimpleNamespace(
                source=str(repo),
                dest=str(dest),
                allowlist=str(allow_path),
                rev="HEAD",
            )
            with mock.patch.object(self.mod.os, "rename", side_effect=flaky_rename), \
                 mock.patch.object(self.mod.time, "sleep", return_value=None):
                self.mod.export(args)

            self.assertGreaterEqual(calls["n"], 3)
            self.assertTrue((dest / "hello.txt").is_file())
            self.assertEqual((dest / "hello.txt").read_text(encoding="utf-8"), "clean export\n")
            self.assertTrue((dest / self.mod.MANIFEST).is_file())


if __name__ == "__main__":
    unittest.main()
