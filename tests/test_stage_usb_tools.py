#!/usr/bin/env python3
"""USB host-tool wire contracts; every network endpoint is loopback-only."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import threading
import unittest

REPO = Path(__file__).resolve().parents[1]
POWERSHELL = "powershell"
USB = "usb:/apps/cavex-recrafted/"
TOKEN = "usb-fixture-token-0123456789abcdef"


class FakeStage:
    """Real framing, hash checks and argv plan replies, with an in-memory USB."""

    def __init__(self):
        self.files = {USB + "cw_boot_trace.txt": b"USB boot trace\n"}
        self.lines = []
        self.errors = []
        self.corrupt_fetches = 0
        self.truncated_fetches = 0
        self.manifest_files = None
        self.connections = 0
        self.ack_hbc_parity = True
        self.old_run_parser = False
        self.old_parsed_paths = None
        self.stop = threading.Event()
        self.sock = socket.socket()
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(4)
        self.sock.settimeout(0.1)
        self.port = self.sock.getsockname()[1]
        self.thread = threading.Thread(target=self.serve, daemon=True)

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *_):
        self.stop.set()
        self.thread.join(5)
        self.sock.close()
        if self.thread.is_alive():
            raise AssertionError("loopback fake did not stop")
        if self.errors:
            raise self.errors[0]

    @staticmethod
    def line(conn):
        data = bytearray()
        while True:
            value = conn.recv(1)
            if not value:
                return None
            if value == b"\n":
                return data.decode("ascii").rstrip("\r")
            data.extend(value)

    @staticmethod
    def reply(conn, reason, **fields):
        conn.sendall((json.dumps({"status": "PASS", "reason": reason, **fields},
                                separators=(",", ":")) + "\n").encode("ascii"))

    def serve(self):
        while not self.stop.is_set():
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            self.connections += 1
            try:
                with conn:
                    conn.settimeout(8)
                    while (line := self.line(conn)) is not None:
                        self.lines.append(line)
                        self.handle(conn, line)
            except BaseException as error:
                self.errors.append(error)
                return

    def handle(self, conn, line):
        if line == "CWHELLO1":
            self.reply(conn, "hello", protocol="CWSTAGE4", token_provisioned=True,
                       token_locked=False, saves_protocol=1,
                       capabilities=["put", "fetch", "delete", "manifest", "auth",
                                     "runprep", "run-experimental", "spaced-paths"])
        elif line.startswith("CWAUTH1"):
            assert line == "CWAUTH1 " + TOKEN, line
            self.reply(conn, "auth_ok")
        elif line.startswith("CWFETCH1 "):
            path = line.split(" ", 1)[1]
            data = self.files[path]
            sha = hashlib.sha256(data).hexdigest()
            if self.corrupt_fetches:
                self.corrupt_fetches -= 1
                sha = "0" * 64
            self.reply(conn, "fetch", bytes=len(data), sha256=sha)
            if self.truncated_fetches:
                self.truncated_fetches -= 1
                conn.sendall(data[:max(1, len(data) // 2)])
                conn.shutdown(socket.SHUT_WR)
                return
            conn.sendall(data)
        elif line.startswith(("CWSTAGE4 ", "CWSTAGE4R ")):
            _, count, sha, path = line.split(" ", 3)
            data = bytearray()
            while len(data) < int(count):
                part = conn.recv(int(count) - len(data))
                assert part, "PUT body closed early"
                data.extend(part)
            assert hashlib.sha256(data).hexdigest() == sha, line
            self.files[path] = bytes(data)
            self.reply(conn, "staged", bytes=len(data), sha256=sha)
        elif line.startswith("CWDELETE1 "):
            _, mode, path = line.split(" ", 2)
            assert mode == "file", line
            self.files.pop(path, None)
            self.reply(conn, "deleted", bytes=1)
        elif line.startswith("CWMANIFEST1"):
            assert line == "CWMANIFEST1 usb", line
            files = self.files if self.manifest_files is None else self.manifest_files
            self.reply(conn, "manifest", files=[
                {"path": path, "exists": True, "bytes": len(data),
                 "sha256": hashlib.sha256(data).hexdigest()}
                for path, data in files.items()])
        elif line.startswith(("CWRUNPREP1 ", "CWRUN1 ")):
            if self.old_run_parser:
                # HEAD cw_stage_two_paths: first path is one token, second
                # path is the rest. valid_sd_path then rejects the flag.
                _, dol, args = line.split(" ", 2)
                self.old_parsed_paths = (dol, args)
                if not dol.startswith(("sd:/", "usb:/")):
                    conn.sendall(b'{"status":"FAIL","reason":"bad_target","bytes":0}\n')
                    return
                raise AssertionError("old-parser negative control must receive a flag")
            fields = line.split(" ")
            parity = len(fields) == 4 and fields[1] == "ios_reload=58"
            verb, dol, args = [fields[0], *fields[2:]] if parity else fields
            dol_data, args_data = self.files[dol], self.files[args]
            tokens = args_data.decode("ascii").split()
            argv0 = "boot.dol"
            if tokens[0].startswith("argv0="):
                argv0 = tokens.pop(0)[len("argv0="):]
            command_bytes = len(argv0) + 2 + sum(len(value) + 1 for value in tokens)
            extra = {"ios_reload": 58, "ahb_access": "not-preserved"} if parity and self.ack_hbc_parity else {}
            self.reply(conn, "launching" if verb == "CWRUN1" else "run_ready", **extra,
                       dol_bytes=len(dol_data), dol_sha256=hashlib.sha256(dol_data).hexdigest(),
                       args_bytes=len(args_data), args_sha256=hashlib.sha256(args_data).hexdigest(),
                       entry_point=0x80004000, min_address=0x80004000, max_address=0x80004100,
                       argv_count=1 + len(tokens), argv_marker_address=0x80004020,
                       argv_marker_file_offset=256, argv_struct_address=0x80004100,
                       argv_struct_bytes=24, command_line_address=0x80004120,
                       command_line_bytes=command_bytes)
        else:
            raise AssertionError("unexpected protocol request: " + line)


class USBTools(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.local = self.root / "payload.bin"
        self.local.write_bytes(b"fake DOL or payload\n")

    def invoke(self, script, server, *args, expect_ok=True, port_parameter="-Port"):
        env = dict(os.environ, PSExecutionPolicyPreference="Bypass")
        result = subprocess.run([
            POWERSHELL, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
            str(REPO / "tools" / script), "-WiiHost", "127.0.0.1",
            port_parameter, str(server.port), "-StageToken", TOKEN, *map(str, args)],
            cwd=REPO, env=env, text=True, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, timeout=35)
        if expect_ok:
            self.assertEqual(result.returncode, 0, result.stdout)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout)
        return result

    def test_usb_fetch_preserves_device_and_retries_transport_eof(self):
        with FakeStage() as stage:
            stage.truncated_fetches = 1
            output = self.root / "trace.txt"
            self.invoke("fetch_wii_stage_file.ps1", stage, "-RemotePath", USB + "cw_boot_trace.txt",
                        "-OutFile", output, "-ConnectTimeoutSeconds", 3)
            self.assertEqual(output.read_bytes(), stage.files[USB + "cw_boot_trace.txt"])
            self.assertEqual(stage.lines.count("CWFETCH1 " + USB + "cw_boot_trace.txt"), 2)

    def test_usb_hash_mismatch_is_fatal_and_preserves_prior_file(self):
        with FakeStage() as stage:
            stage.corrupt_fetches = 1
            output = self.root / "prior-trace.txt"
            output.write_bytes(b"prior verified trace")
            result = self.invoke("fetch_wii_stage_file.ps1", stage, "-RemotePath", USB + "cw_boot_trace.txt",
                                 "-OutFile", output, "-ConnectTimeoutSeconds", 3, expect_ok=False)
            self.assertIn("sha256 mismatch", result.stdout)
            self.assertEqual(output.read_bytes(), b"prior verified trace")
            self.assertEqual(stage.lines.count("CWFETCH1 " + USB + "cw_boot_trace.txt"), 1)
            self.assertEqual(sorted(path.name for path in self.root.iterdir()),
                             ["payload.bin", "prior-trace.txt"])

    def test_usb_put_and_zero_byte_put(self):
        with FakeStage() as stage:
            for data, name in [(b"USB file\n", "file.txt"), (b"", "empty.txt")]:
                with self.subTest(name=name):
                    self.local.write_bytes(data)
                    self.invoke("put_wii_stage_file.ps1", stage, "-LocalPath", self.local,
                                "-RemotePath", USB + name, "-ConnectTimeoutSeconds", 3)
                    self.assertEqual(stage.files[USB + name], data)

    def test_sd_put_unchanged(self):
        with FakeStage() as stage:
            path = "sd:/apps/cavex-recrafted/test.txt"
            self.invoke("put_wii_stage_file.ps1", stage, "-LocalPath", self.local,
                        "-RemotePath", path, "-ConnectTimeoutSeconds", 3)
            self.assertEqual(stage.files[path], self.local.read_bytes())

    def test_legacy_sd_paths_round_trip_through_clients(self):
        with FakeStage() as stage:
            for path in ("sd:/config_wii.json", "sd:/apps/CavEX/saves/Old World/level.dat"):
                with self.subTest(path=path):
                    output = self.root / "legacy-readback"
                    self.invoke("put_wii_stage_file.ps1", stage, "-LocalPath", self.local,
                                "-RemotePath", path, "-ConnectTimeoutSeconds", 3)
                    self.invoke("fetch_wii_stage_file.ps1", stage, "-RemotePath", path,
                                "-OutFile", output, "-ConnectTimeoutSeconds", 3)
                    self.assertEqual(output.read_bytes(), self.local.read_bytes())
                    self.invoke("delete_wii_stage_path.ps1", stage, "-RemotePath", path,
                                "-LockPath", self.root / "test-rig-lock", "-ConnectTimeoutSeconds", 3)
                    self.assertIn("CWDELETE1 file " + path, stage.lines)
                    self.assertNotIn(path, stage.files)

    def test_usb_delete_uses_only_temporary_test_lock(self):
        with FakeStage() as stage:
            self.invoke("delete_wii_stage_path.ps1", stage, "-RemotePath", USB + "cw_boot_trace.txt",
                        "-LockPath", self.root / "test-rig-lock", "-ConnectTimeoutSeconds", 3)
            self.assertIn("CWDELETE1 file " + USB + "cw_boot_trace.txt", stage.lines)
            self.assertNotIn(USB + "cw_boot_trace.txt", stage.files)
            self.assertFalse((self.root / "test-rig-lock").exists())

    def stage_args(self):
        return ["-DolPath", self.local, "-AllowDirty", "-AssumeServerRunning", "-SkipServerBuild",
                "-SkipLocalLaunchPlanPreflight", "-Netmask", "255.0.0.0", "-Profile", "none",
                "-LaunchAfterStage", "-RunId", "usb-wire-fixture", "-StageConnectTimeoutSeconds", 3]

    def test_usb_staging_device_argv0_and_targetpath(self):
        for selector in [["-TargetDevice", "usb"], ["-TargetDevice", "USB"], ["-Argv0", USB + "boot.dol"],
                         ["-TargetPath", USB + "boot.dol"],
                         ["-TargetDevice", "usb", "-Argv0", "boot.dol"]]:
            with self.subTest(selector=selector), FakeStage() as stage:
                self.invoke("stage_wii_dol.ps1", stage, *self.stage_args(), *selector)
                self.assertEqual(stage.files[USB + "boot.dol"], self.local.read_bytes())
                self.assertEqual(stage.files[USB + "cw_run_args.txt"],
                                 ("argv0=" + USB + "boot.dol\nnoop\n").encode("ascii"))
                for verb in ["CWRUNPREP1", "CWRUN1"]:
                    self.assertIn(f"{verb} {USB}boot.dol {USB}cw_run_args.txt", stage.lines)
                self.assertFalse(any(path.startswith("sd:") for path in stage.files))

    def test_hbc_parity_is_request_local_and_default_wire_is_unchanged(self):
        for enabled in [False, True]:
            with self.subTest(enabled=enabled), FakeStage() as stage:
                self.invoke("stage_wii_dol.ps1", stage, *self.stage_args(),
                            "-TargetDevice", "usb", *(["-HbcParity"] if enabled else []))
                mode = "ios_reload=58 " if enabled else ""
                for verb in ["CWRUNPREP1", "CWRUN1"]:
                    self.assertIn(f"{verb} {mode}{USB}boot.dol {USB}cw_run_args.txt", stage.lines)
                self.assertEqual(stage.files[USB + "cw_run_args.txt"],
                                 ("argv0=" + USB + "boot.dol\nnoop\n").encode("ascii"))

    def test_pretend_usb_stages_on_sd_preserving_usb_argv0(self):
        sd = "sd:/apps/cavex-recrafted/"
        args = self.stage_args()
        args[args.index("-Profile") + 1] = "heartbeat_selftest"
        with FakeStage() as stage:
            self.invoke("stage_wii_dol.ps1", stage, *args,
                        "-Argv0", USB + "boot.dol", "-Set", "rig.pretend_usb=1")
            self.assertEqual(stage.files[sd + "boot.dol"], self.local.read_bytes())
            args = stage.files[sd + "cw_run_args.txt"].decode("ascii")
            self.assertIn("argv0=" + USB + "boot.dol\n", args)
            self.assertIn("--cw-set rig.pretend_usb=1", args)
            for verb in ["CWRUNPREP1", "CWRUN1"]:
                self.assertIn(f"{verb} {sd}boot.dol {sd}cw_run_args.txt", stage.lines)
            self.assertNotIn(USB + "boot.dol", stage.files)

    def test_hbc_parity_refuses_unacknowledged_prep_before_launch(self):
        with FakeStage() as stage:
            stage.ack_hbc_parity = False
            result = self.invoke("stage_wii_dol.ps1", stage, *self.stage_args(),
                                 "-TargetDevice", "usb", "-HbcParity", expect_ok=False)
            self.assertIn("did not acknowledge HbcParity", result.stdout)
            self.assertFalse(any(line.startswith("CWRUN1 ") for line in stage.lines))

    def test_hbc_parity_no_run_args_refused_before_network(self):
        with FakeStage() as stage:
            result = self.invoke("stage_wii_dol.ps1", stage, *self.stage_args(),
                                 "-NoRunArgs", "-HbcParity", expect_ok=False)
            self.assertIn("HbcParity requires run preparation", result.stdout)
            self.assertEqual(stage.connections, 0)

    def test_hbc_parity_old_parser_rejects_flag_before_run(self):
        with FakeStage() as stage:
            stage.old_run_parser = True
            result = self.invoke("stage_wii_dol.ps1", stage, *self.stage_args(),
                                 "-TargetDevice", "usb", "-HbcParity", expect_ok=False)
            self.assertIn('runprep failed:', result.stdout)
            self.assertIn('bad_target', result.stdout)
            self.assertIn(f"CWRUNPREP1 ios_reload=58 {USB}boot.dol {USB}cw_run_args.txt",
                          stage.lines)
            self.assertEqual(stage.old_parsed_paths,
                             ("ios_reload=58", f"{USB}boot.dol {USB}cw_run_args.txt"))
            self.assertFalse(any(line.startswith("CWRUN1 ") for line in stage.lines))

    def test_contradictory_devices_fail_before_network(self):
        for selector in [["-TargetDevice", "usb", "-TargetPath", "sd:/apps/cavex-recrafted/boot.dol"],
                         ["-TargetDevice", "sd", "-Argv0", USB + "boot.dol"],
                         ["-TargetPath", USB + "boot.dol", "-Argv0", "sd:/apps/cavex-recrafted/boot.dol"]]:
            with self.subTest(selector=selector), FakeStage() as stage:
                result = self.invoke("stage_wii_dol.ps1", stage, *self.stage_args(), *selector, expect_ok=False)
                self.assertIn("Conflicting", result.stdout)
                self.assertEqual(stage.connections, 0)
            with self.subTest(runner_selector=selector), FakeStage() as stage:
                result = self.invoke("run_staged_wii_hardware.ps1", stage,
                                     "-DolPath", self.local, "-Profile", "none", "-NoCollect",
                                     "-OutRoot", self.root / "refused-run", *selector,
                                     port_parameter="-StagePort", expect_ok=False)
                self.assertIn("Conflicting", result.stdout)
                self.assertEqual(stage.connections, 0)

    def test_usb_manifest_device_and_argv0(self):
        for selector in [["-Device", "usb"], ["-Device", "USB"], ["-Argv0", USB + "boot.dol"]]:
            with self.subTest(selector=selector), FakeStage() as stage:
                output = self.root / "manifest.json"
                self.invoke("get_wii_stage_manifest.ps1", stage, *selector, "-OutFile", output,
                            "-ConnectTimeoutSeconds", 3)
                manifest = json.loads(output.read_text(encoding="utf-8-sig"))
                self.assertTrue(all(value["path"].startswith("usb:") for value in manifest["files"]))
                self.assertIn("CWMANIFEST1 usb", stage.lines)

    def test_usb_manifest_refuses_sd_game_evidence(self):
        with FakeStage() as stage:
            stage.manifest_files = {"sd:/apps/cavex-recrafted/cw_boot_trace.txt": b"wrong device"}
            output = self.root / "wrong-manifest.json"
            self.invoke("get_wii_stage_manifest.ps1", stage, "-Device", "usb", "-OutFile", output,
                        "-ConnectTimeoutSeconds", 3, expect_ok=False)
            self.assertFalse(output.exists(), "wrong-device evidence must not become a manifest")

    def test_usb_report_fetch_covers_fault_hang_and_fallbacks(self):
        with FakeStage() as stage:
            names = ["cw_boot_trace.txt", "cw_tel_trace.txt", "hang_report.txt",
                     "hang_report_8.txt", "fault_report.txt", "fbguard_report.txt",
                     "diagnostics/hang_report_2.txt", "diagnostics/fault_report.txt",
                     "diagnostics/fbguard_report.txt"]
            stage.files = {USB + name: (name + " USB\n").encode("ascii") for name in names}
            output = self.root / "reports"
            self.invoke("get_wii_stage_manifest.ps1", stage, "-Argv0", USB + "boot.dol",
                        "-OutFile", self.root / "reports.json", "-ReportsDirectory", output,
                        "-ConnectTimeoutSeconds", 3)
            for name in names:
                self.assertEqual((output / name.replace("/", "_")).read_bytes(), stage.files[USB + name])
                self.assertIn("CWFETCH1 " + USB + name, stage.lines)

    def test_runner_forwards_device_to_collection(self):
        # Inspect only forwarding expressions: executing the remaining runner
        # would stage/launch a game. Wire behavior is tested above independently.
        runner = (REPO / "tools/run_staged_wii_hardware.ps1").read_text(encoding="utf-8-sig")
        start = runner.index("$collectArgs = @(")
        end = runner.index("@collectArgs", start)
        forwarding = runner[start:end]
        self.assertIn('"-Argv0"', forwarding)
        self.assertIn('"-StagePort"', forwarding)
        self.assertIn('"-StageToken"', forwarding)

    def test_collection_uses_physical_device_for_pretend_usb(self):
        runner = (REPO / "tools/run_staged_wii_hardware.ps1").read_text(encoding="utf-8-sig")
        start = runner.index("$collectArgs = @(")
        end = runner.index("if($Journey.Count", start)
        for pretend, device in [(True, "sd"), (False, "usb")]:
            code = ("$pretendUsb=$" + str(pretend).lower()
                    + "; $TargetDevice='" + device + "'; $Argv0='" + USB + "boot.dol'; "
                    + "$RepoRoot='.'; " + runner[start:end]
                    + "; ConvertTo-Json -InputObject @($collectArgs)")
            r = subprocess.run([POWERSHELL, "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", code],
                               text=True, capture_output=True, timeout=20)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            args = json.loads(r.stdout)
            self.assertEqual(args[args.index("-Device") + 1], device)
            self.assertEqual(args[args.index("-Argv0") + 1], device + ":/apps/cavex-recrafted/boot.dol")

    def test_runner_usb_remote_snapshot_and_restore_python_arguments(self):
        capture = self.root / "capture-python.ps1"
        received = self.root / "python-argv.json"
        capture.write_text(
            "@{argv=@($args); token=$env:CW_STAGE_TOKEN} | ConvertTo-Json | Set-Content -Encoding UTF8 -LiteralPath '"
            + str(received).replace("'", "''") + "'\n$global:LASTEXITCODE = 0\n",
            encoding="utf-8")
        for phase in ["snapshot", "restore"]:
            for selector, device in [(["-TargetDevice", "usb"], "usb"),
                                    (["-TargetDevice", "USB"], "usb"),
                                    (["-Argv0", USB + "boot.dol"], "usb"),
                                    (["-Argv0", USB + "boot.dol", "-Set", "rig.pretend_usb=1"], "sd"),
                                    (["-TargetDevice", "sd", "-Argv0", USB + "boot.dol",
                                      "-Set", "rig.pretend_usb=1"], "sd"),
                                    (["-TargetDevice", "usb", "-Argv0", "boot.dol"], "usb")]:
                with self.subTest(phase=phase, selector=selector), FakeStage() as stage:
                    self.invoke("run_staged_wii_hardware.ps1", stage,
                                "-Profile", "new_player_journey", "-JourneyCardStep", phase,
                                "-RemoteSaves", "-RunId", "usb-journey-args", "-DolPath", self.local,
                                "-ExpectedBuild", "abc1234_01.02", "-OutRoot", self.root / "run",
                                "-Python", capture, *selector, port_parameter="-StagePort")
                    captured = json.loads(received.read_text(encoding="utf-8-sig"))
                    argv = captured["argv"]
                    self.assertEqual(captured["token"], TOKEN)
                    self.assertEqual(argv[1], phase)
                    self.assertEqual(argv[argv.index("--device") + 1], device)
                    self.assertEqual(argv[argv.index("--port") + 1], str(stage.port))
                    self.assertEqual(argv[argv.index("--remote") + 1], "127.0.0.1")
                    self.assertEqual(stage.connections, 0, "snapshot hook must not launch or stage")

    def test_runner_restores_remote_auth_environment_after_snapshot_success_or_failure(self):
        capture = self.root / "capture-auth.ps1"
        wrapper = self.root / "invoke-runner.ps1"
        received = self.root / "auth.json"
        restored = self.root / "restored-auth.json"
        wrapper.write_text(
            "param([string]$Runner,[string]$Capture,[string]$Root,[string]$Result,[string]$Token)\n"
            "$ErrorActionPreference='Stop'\n$env:CW_STAGE_TOKEN='original-host-token'\n"
            "try { & $Runner -WiiHost 127.0.0.1 -Profile new_player_journey "
            "-JourneyCardStep snapshot -RemoteSaves -RunId usb-auth-fixture "
            "-TargetDevice usb -Python $Capture -OutRoot $Root -StageToken $Token } catch {}\n"
            "@{token=$env:CW_STAGE_TOKEN} | ConvertTo-Json | Set-Content -Encoding UTF8 -LiteralPath $Result\n",
            encoding="utf-8")
        for code in [0, 1]:
            with self.subTest(python_exit=code):
                capture.write_text(
                    "@{token=$env:CW_STAGE_TOKEN} | ConvertTo-Json | Set-Content -Encoding UTF8 -LiteralPath '"
                    + str(received).replace("'", "''") + f"'\n$global:LASTEXITCODE={code}\n",
                    encoding="utf-8")
                result = subprocess.run([
                    POWERSHELL, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(wrapper),
                    "-Runner", str(REPO / "tools/run_staged_wii_hardware.ps1"),
                    "-Capture", str(capture), "-Root", str(self.root / "run"),
                    "-Result", str(restored), "-Token", TOKEN],
                    cwd=REPO, text=True, capture_output=True, timeout=20)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(json.loads(received.read_text(encoding="utf-8-sig"))["token"], TOKEN)
                self.assertEqual(json.loads(restored.read_text(encoding="utf-8-sig"))["token"],
                                 "original-host-token")

    def test_complete_runner_usb_launch_uses_default_environment_auth(self):
        self.check_complete_runner_usb_launch(False)

    def test_complete_runner_forwards_hbc_parity(self):
        self.check_complete_runner_usb_launch(True)

    def check_complete_runner_usb_launch(self, parity):
        # Real local launch-plan verifier, never a build or console. The DOL
        # has one text section and the exact argv marker the verifier needs.
        dol = bytearray(0x200)
        for offset, value in [(0x00, 0x100), (0x48, 0x80004000), (0x90, 0x100),
                              (0xD8, 0x80006000), (0xDC, 0x2000), (0xE0, 0x80004020),
                              (0x124, 0x5F617267)]:
            dol[offset:offset+4] = value.to_bytes(4, "big")
        self.local.write_bytes(dol)
        verifier = os.environ.get("CW_LAUNCH_PLAN_VERIFIER")
        if not verifier:
            verifier = str(Path(__file__).resolve().parents[1] / "build-verify" /
                           ("verify_wii_launch_plan.exe" if os.name == "nt" else "verify_wii_launch_plan"))
        self.assertTrue(Path(verifier).is_file(), "existing launch verifier required; test never builds")
        env = dict(os.environ, PSExecutionPolicyPreference="Bypass", CW_STAGE_TOKEN=TOKEN,
                   CW_LAUNCH_PLAN_VERIFIER=verifier)
        with FakeStage() as stage:
            result = subprocess.run([
                POWERSHELL, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                str(REPO / "tools/run_staged_wii_hardware.ps1"), "-WiiHost", "127.0.0.1",
                "-StagePort", str(stage.port), "-TargetDevice", "USB", "-DolPath", str(self.local),
                "-Profile", "none", "-SkipStageMailboxFetch", "-AllowDirty", "-NoCollect",
                "-OutRoot", str(self.root / "run"), "-RunId", "usb-default-auth",
                "-LaunchAfterStage", "-StageConnectTimeoutSeconds", "3",
                *(["-HbcParity"] if parity else [])],
                cwd=REPO, env=env, text=True, capture_output=True, timeout=35)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("CWAUTH1 " + TOKEN, stage.lines)
            self.assertEqual(stage.files[USB + "boot.dol"], bytes(dol))
            self.assertEqual(stage.files[USB + "cw_run_args.txt"],
                             ("argv0=" + USB + "boot.dol\nnoop\n").encode("ascii"))
            mode = "ios_reload=58 " if parity else ""
            self.assertIn(f"CWRUNPREP1 {mode}{USB}boot.dol {USB}cw_run_args.txt", stage.lines)
            self.assertIn(f"CWRUN1 {mode}{USB}boot.dol {USB}cw_run_args.txt", stage.lines)


def main():
    global REPO, POWERSHELL
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=Path, default=REPO)
    parser.add_argument("--powershell", required=True)
    args, remainder = parser.parse_known_args()
    REPO, POWERSHELL = args.repo.resolve(), args.powershell
    return 0 if unittest.main(argv=[__file__, *remainder], exit=False).result.wasSuccessful() else 1


if __name__ == "__main__":
    raise SystemExit(main())
