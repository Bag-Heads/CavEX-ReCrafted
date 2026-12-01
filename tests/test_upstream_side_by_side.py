"""B5 uses synthetic files and an isolated fake card; no upstream bytes."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest import mock
from contextlib import nullcontext

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import upstream_side_by_side as b5

_ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")


def shown_text(result):
    """The words a PowerShell run printed, without host formatting.

    pwsh 7 (the GitHub ubuntu-26.04 runner, 2026-12-01) prints an uncaught
    throw in ConciseView: ANSI colours, and the message wrapped at the host
    width with each continuation line prefixed by "     | ". Windows
    PowerShell 5.1 prints it on one line. Strip the colours and the
    continuation prefixes and collapse whitespace, so the check is on the
    message the script threw, on either host."""
    text = _ANSI.sub("", result.stdout + result.stderr)
    text = re.sub(r"\n[ \t]*\|[ \t]?", " ", text)
    return " ".join(text.split())


class FakeCard:
    host, device, port = "fake", "sd", 39019
    saves_root = "sd:/apps/cavex"

    def __init__(self, card):
        self.root = card / "apps/cavex"
        self.calls = []

    def path(self, path):
        assert path == self.saves_root or path.startswith(self.saves_root + "/")
        return self.root / path[len(self.saves_root):].lstrip("/")

    def saves_tree(self):
        if not self.root.exists():
            return None
        return {n: dict(sha256=d, bytes=0 if d is None else (self.root / n).stat().st_size)
                for n, d in b5.inventory(self.root).items()}

    def fetch(self, path):
        return self.path(path).read_bytes()

    def put(self, path, data):
        self.calls.append(("put", path))
        target = self.path(path)
        target.parent.mkdir(parents=True, exist_ok=True)
        with target.open("xb") as output:
            output.write(data)

    def delete(self, path, mode):
        self.calls.append(("delete", path))
        target = self.path(path)
        target.rmdir() if mode == "dir" else target.unlink()


class FixtureTest(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        pending = mock.patch.object(b5, "PENDING_ROOT", self.root / "pending", create=True)
        pending.start()
        self.addCleanup(pending.stop)
        self.source = self.root / "synthetic"
        (self.source / "saves/empty").mkdir(parents=True)
        (self.source / "boot.dol").write_bytes(b"SYNTHETIC DATA ONLY")
        (self.source / "saves/.hidden").write_bytes(b"abcd")
        (self.source / "zero").write_bytes(b"")
        self.manifest = self.root / "manifest.json"
        self.manifest.write_text(json.dumps({"apps/cavex/" + n: d
            for n, d in b5.inventory(self.source).items() if d is not None}))
        self.receipt = self.root / "receipt"
        self.card = FakeCard(self.root / "card")

    def prepare(self):
        b5.prepare(self.card, self.source, self.manifest, self.receipt, "b5")

    def test_identical_place_verify_cleanup(self):
        self.prepare()
        result = b5.verify(self.card, self.receipt, "b5")
        self.assertEqual(result["status"], "PASS")
        self.assertEqual(result["actual_files"], 3)
        self.assertTrue((self.card.root / "saves/empty").is_dir())
        b5.cleanup(self.card, self.receipt, "b5")
        self.assertFalse(self.card.root.exists())

    def test_one_changed_byte_fails_and_is_never_deleted(self):
        self.prepare()
        (self.card.root / "saves/.hidden").write_bytes(b"abce")
        with self.assertRaisesRegex(ValueError, "upstream changed"):
            b5.verify(self.card, self.receipt, "b5")
        after = json.loads((self.receipt / "after.json").read_text())
        self.assertEqual(after["status"], "FAIL")
        self.assertEqual(after["actual_files"], after["expected_files"])
        self.assertEqual(after["entries"]["saves/.hidden"]["sha256"], b5.sha(b"abce"))
        with self.assertRaisesRegex(ValueError, "saves/.hidden"):
            b5.cleanup(self.card, self.receipt, "b5")
        self.assertEqual((self.card.root / "saves/.hidden").read_bytes(), b"abce")
        self.assertNotIn(("delete", self.card.saves_root + "/saves/.hidden"), self.card.calls)
        self.assertEqual(json.loads((self.receipt / "cleanup.json").read_text())["status"], "FAIL")

    def test_unfinished_receipt_blocks_a_fresh_output_directory(self):
        self.prepare()
        calls = list(self.card.calls)
        with self.assertRaisesRegex(ValueError, "unfinished receipt"):
            b5.prepare(self.card, self.source, self.manifest,
                       self.root / "another-run/upstream-side-by-side", "next")
        self.assertEqual(self.card.calls, calls)
        b5.verify(self.card, self.receipt, "b5")
        b5.cleanup(self.card, self.receipt, "b5")
        b5.prepare(self.card, self.source, self.manifest,
                   self.root / "another-run/upstream-side-by-side", "next")

    def test_unreachable_stage_keeps_pending_ownership_until_explicit_cleanup(self):
        self.prepare()
        with mock.patch.object(b5, "remote_read", side_effect=ConnectionRefusedError("Stage unreachable")):
            for phase in (b5.verify, b5.cleanup):
                with self.assertRaises(ConnectionRefusedError):
                    phase(self.card, self.receipt, "b5")
        self.assertFalse((self.receipt / "cleanup.json").exists())
        with self.assertRaisesRegex(ValueError, "unfinished receipt"):
            b5.prepare(self.card, self.source, self.manifest, self.root / "next", "next")
        b5.cleanup(self.card, self.receipt, "b5")
        self.assertFalse(b5.pending_path(self.card).exists())

    def test_wait_retries_unreachable_stage_and_refuses_auth_failures(self):
        stage = b5.UpstreamTransport("fake.invalid")
        with mock.patch.object(stage, "connection", side_effect=[ConnectionRefusedError(), nullcontext()]) as connect, \
             mock.patch.object(b5.time, "sleep"):
            b5.wait_for_stage(stage, 10)
            self.assertEqual(connect.call_count, 2)
        with mock.patch.object(stage, "connection", side_effect=ConnectionRefusedError()):
            with self.assertRaises(ConnectionRefusedError):
                b5.wait_for_stage(stage, 0)
        with mock.patch.object(stage, "connection", side_effect=ValueError("AUTH refused")) as connect:
            with self.assertRaisesRegex(ValueError, "AUTH refused"):
                b5.wait_for_stage(stage, 10)
            self.assertEqual(connect.call_count, 1)

    def test_cleanup_fetches_bytes_before_deleting_even_if_listing_is_stale(self):
        self.prepare()
        original = self.card.saves_tree()
        (self.card.root / "boot.dol").write_bytes(b"USER SAVE CONTENTS")
        with mock.patch.object(self.card, "saves_tree", return_value=original):
            with self.assertRaisesRegex(ValueError, "boot.dol"):
                b5.cleanup(self.card, self.receipt, "b5")
        self.assertEqual((self.card.root / "boot.dol").read_bytes(), b"USER SAVE CONTENTS")

    def test_partial_put_scratch_with_different_bytes_is_retained(self):
        self.prepare()
        (self.card.root / "boot.dol.tmp").write_bytes(b"user")
        with self.assertRaisesRegex(ValueError, "boot.dol.tmp"):
            b5.cleanup(self.card, self.receipt, "b5")
        self.assertEqual((self.card.root / "boot.dol.tmp").read_bytes(), b"user")

    def test_missing_extra_and_empty_directory_differences_fail(self):
        for change in ("missing", "extra", "empty"):
            with self.subTest(change=change):
                self.prepare()
                if change == "missing":
                    (self.card.root / "zero").unlink()
                elif change == "extra":
                    (self.card.root / "extra").write_bytes(b"new")
                else:
                    (self.card.root / "saves/empty").rmdir()
                with self.assertRaisesRegex(ValueError, "upstream changed"):
                    b5.verify(self.card, self.receipt, "b5")
                if change == "extra":
                    with self.assertRaises(ValueError):
                        b5.cleanup(self.card, self.receipt, "b5")
                    self.assertEqual((self.card.root / "extra").read_bytes(), b"new")
                    (self.card.root / "extra").unlink()
                b5.cleanup(self.card, self.receipt, "b5")
                shutil.rmtree(self.receipt)

    def test_preexisting_identical_is_never_written_or_removed(self):
        shutil.copytree(self.source, self.card.root)
        self.prepare()
        b5.verify(self.card, self.receipt, "b5")
        b5.cleanup(self.card, self.receipt, "b5")
        self.assertEqual(b5.inventory(self.source), b5.inventory(self.card.root))
        self.assertEqual(self.card.calls, [])

    def test_preexisting_different_refuses_without_writes(self):
        self.card.root.mkdir(parents=True)
        (self.card.root / "keeper").write_bytes(b"keep")
        with self.assertRaisesRegex(ValueError, "pre-existing upstream differs"):
            self.prepare()
        self.assertEqual(self.card.calls, [])

    def test_wrong_source_manifest_and_identity_fail_closed(self):
        (self.source / "zero").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "source/manifest"):
            self.prepare()
        self.assertEqual(self.card.calls, [])
        (self.source / "zero").write_bytes(b"")
        self.prepare()
        with self.assertRaisesRegex(ValueError, "identity mismatch"):
            b5.cleanup(self.card, self.receipt, "another-run")
        self.assertTrue(self.card.root.exists())

    def test_partial_placement_cleanup(self):
        original = self.card.put
        def interrupted(path, data):
            original(path, data)
            raise OSError("lost reply after placement")
        with mock.patch.object(self.card, "put", side_effect=interrupted):
            with self.assertRaises(OSError):
                self.prepare()
        b5.cleanup(self.card, self.receipt, "b5")
        self.assertFalse(self.card.root.exists())

    def test_fixture_envelope_only_wraps_mutations(self):
        stage = b5.UpstreamTransport("fake")
        sock = mock.Mock()
        stage.send(sock, "CWSTAGE4 0 " + b5.sha(b"") + " sd:/apps/cavex/zero")
        self.assertTrue(sock.sendall.call_args[0][0].startswith(b"CWB5FIXTURE1 CWSTAGE4 "))
        stage.send(sock, "CWDELETE1 dir sd:/apps/cavex")
        self.assertEqual(sock.sendall.call_args[0][0], b"CWB5FIXTURE1 CWDELETE1 dir sd:/apps/cavex\n")
        stage.send(sock, "CWFETCH1 sd:/apps/cavex/zero")
        self.assertEqual(sock.sendall.call_args[0][0], b"CWFETCH1 sd:/apps/cavex/zero\n")

    def test_missing_root_is_explicit_and_other_failures_stay_failures(self):
        stage = b5.UpstreamTransport("fake")
        with mock.patch.object(stage, "connection", side_effect=lambda: nullcontext(mock.Mock())), \
             mock.patch.object(stage, "line", return_value=dict(status="FAIL", reason="root_missing")) as reply:
            self.assertIsNone(stage.saves_tree())
            reply.return_value = dict(status="FAIL", reason="root_error")
            with self.assertRaisesRegex(ValueError, "root_error"):
                stage.saves_tree()


@unittest.skipUnless(shutil.which("powershell") or shutil.which("pwsh"),
                     "PowerShell (powershell or pwsh) is not available on this host")
class RunnerTest(unittest.TestCase):
    def test_switches_require_migration_collection_and_a_complete_pair(self):
        powershell = shutil.which("powershell") or shutil.which("pwsh")
        for options in (["-UpstreamSideBySide", "source"], ["-UpstreamManifest", "manifest"],
                        ["-UpstreamSideBySide", "source", "-UpstreamManifest", "manifest"],
                        ["-Profile", "save_migrate", "-NoCollect", "-UpstreamSideBySide", "source", "-UpstreamManifest", "manifest"]):
            with self.subTest(options=options):
                result = subprocess.run([powershell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                    str(ROOT / "tools/run_staged_wii_hardware.ps1"), "-WiiHost", "fake.invalid", *options],
                    capture_output=True, text=True, timeout=10)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("require save_migrate with collection enabled", shown_text(result))

    def test_real_runner_success_and_failures_cleanup_and_verdict(self):
        powershell = shutil.which("powershell") or shutil.which("pwsh")
        self.assertIsNotNone(powershell, "PowerShell is required for the real runner test")
        for mode in ("ok", "changed", "collect-fail", "stage-fail", "prepare-fail", "cleanup-fail", "default",
                     "stage-unreachable", "stage-recovers", "old-receipt"):
            with self.subTest(mode=mode), TemporaryDirectory() as temp:
                root = Path(temp)
                tools = root / "tools"
                tools.mkdir()
                for name in ("run_staged_wii_hardware.ps1", "soak_options.ps1"):
                    shutil.copyfile(ROOT / "tools" / name, tools / name)
                events = root / "events.txt"
                # All child operations are local stubs. No socket or device is used.
                (tools / "stage_wii_dol.ps1").write_text(
                    f"Add-Content '{events.as_posix()}' stage\nexit {1 if mode == 'stage-fail' else 0}\n")
                (tools / "put_wii_stage_file.ps1").write_text("exit 0\n")
                (tools / "invoke_wii_power_cycle.ps1").write_text(
                    f"Add-Content '{events.as_posix()}' power-cycle\n"
                    f"New-Item -ItemType File -Force '{root.as_posix()}/power-called' | Out-Null\nexit 0\n")
                (tools / "collect_staged_wii.ps1").write_text(
                    f"Add-Content '{events.as_posix()}' collect\n"
                    f"New-Item -ItemType Directory -Force '{root.as_posix()}/out' | Out-Null\n"
                    f"'{{\"status\":\"PASS\"}}' | Set-Content '{root.as_posix()}/out/PASS.json'\n"
                    f"exit {1 if mode in ('collect-fail', 'stage-unreachable', 'stage-recovers') else 0}\n")
                (tools / "upstream_side_by_side.py").write_text(
                    "import json,sys\nfrom pathlib import Path\n"
                    f"events=Path({str(events)!r})\n"
                    "phase=sys.argv[1]\n"
                    "with events.open('a') as out: out.write(phase+'\\n')\n"
                    "receipt=Path(sys.argv[sys.argv.index('--receipt')+1])\n"
                    "if phase=='prepare':\n"
                    " receipt.mkdir(parents=True)\n"
                    " (receipt/'before.json').write_text('{}')\n"
                    f"unreachable={mode!r}=='stage-unreachable' or ({mode!r}=='stage-recovers' and not (events.parent/'power-called').exists())\n"
                    "if phase!='prepare' and unreachable: sys.exit('Stage unreachable')\n"
                    f"if phase=='cleanup' and {mode!r}!='cleanup-fail': (receipt/'cleanup.json').write_text('{{\"status\":\"PASS\"}}')\n"
                    f"sys.exit(1 if (phase, {mode!r}) in [('verify','changed'),('prepare','prepare-fail'),('cleanup','cleanup-fail')] else 0)\n")
                args = [powershell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                    str(tools / "run_staged_wii_hardware.ps1"), "-WiiHost", "fake.invalid",
                    "-Profile", "save_migrate", "-RunId", "b5", "-ExpectedBuild", "abc1234_01.02",
                    "-OutRoot", str(root / "out"), "-SkipStageMailboxFetch", "-Python", sys.executable]
                if mode != "default":
                    args += ["-UpstreamSideBySide", str(root / "source"), "-UpstreamManifest", str(root / "manifest")]
                if mode in ("stage-unreachable", "stage-recovers"):
                    args += ["-PowerCycleOnFailure", "-PowerCycleCommand", "unused-local-stub"]
                if mode == "old-receipt":
                    old = root / "out/upstream-side-by-side/before.json"
                    old.parent.mkdir(parents=True)
                    old.write_text('{"old":"unfinished"}')
                result = subprocess.run(args, capture_output=True, text=True, timeout=30,
                    env=dict(os.environ, PSExecutionPolicyPreference="Bypass"))
                calls = events.read_text().splitlines() if events.exists() else []
                self.assertEqual(result.returncode == 0, mode in ("ok", "default"), result.stdout + result.stderr)
                if mode == "default":
                    self.assertEqual(calls, ["stage", "collect"])
                elif mode == "old-receipt":
                    self.assertEqual(calls, [])
                    self.assertEqual(old.read_text(), '{"old":"unfinished"}')
                    self.assertIn("unfinished receipt", shown_text(result))
                else:
                    self.assertEqual(calls[0], "prepare", result.stdout + result.stderr)
                    if mode in ("stage-unreachable", "stage-recovers"):
                        self.assertEqual(calls.count("power-cycle"), 1, result.stdout + result.stderr)
                        self.assertLess(calls.index("power-cycle"), calls.index("wait"))
                        if mode == "stage-unreachable":
                            self.assertNotIn("verify", calls)
                            self.assertNotIn("cleanup", calls)
                            self.assertFalse((root / "out/upstream-side-by-side/cleanup.json").exists())
                        else:
                            self.assertEqual(calls[-3:], ["wait", "verify", "cleanup"])
                        self.assertTrue((root / "out/upstream-side-by-side/before.json").exists())
                        if mode == "stage-recovers":
                            continue
                        self.assertFalse((root / "out/PASS.json").exists())
                        continue
                    self.assertEqual(calls[-2:], ["verify", "cleanup"], result.stdout + result.stderr)
                    if mode in ("changed", "cleanup-fail"):
                        self.assertFalse((root / "out/PASS.json").exists())
                        fail = json.loads((root / "out/FAIL.json").read_text(encoding="utf-8-sig"))
                        self.assertEqual(fail["reason"], "upstream_side_by_side")


if __name__ == "__main__":
    unittest.main()
