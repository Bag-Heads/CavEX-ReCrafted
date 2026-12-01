"""Exercise both production FETCH clients against loopback TCP resets, never a Wii."""
import argparse
from contextlib import redirect_stderr
import hashlib
import io
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import threading


PAYLOAD = (bytes(range(256)) * 13073)[:3346432]
DIGEST = hashlib.sha256(PAYLOAD).hexdigest()


def line(conn):
    data = bytearray()
    while True:
        byte = conn.recv(1)
        if not byte:
            raise AssertionError("client closed before command")
        if byte == b"\n":
            return data.decode("ascii")
        data.extend(byte)


def fake_server(modes, remote):
    listener = socket.socket()
    listener.bind(("127.0.0.1", 0))
    listener.listen(5)
    listener.settimeout(15)
    port = listener.getsockname()[1]
    errors, calls = [], []

    def serve():
        try:
            with listener:
                for mode in modes:
                    conn, _ = listener.accept()
                    with conn:
                        conn.settimeout(10)
                        calls.append(mode)
                        def reply(value):
                            conn.sendall((json.dumps(value) + "\n").encode())
                        assert line(conn) == "CWHELLO1"
                        if mode == "reset-hello":
                            pass
                        else:
                            reply(dict(status="PASS", protocol="CWSTAGE4", capabilities=[
                                "put", "fetch", "delete", "saves-list", "saves-hash", "spaced-paths"]))
                            assert line(conn).startswith("CWAUTH1")
                            reply(dict(status="PASS"))
                            assert line(conn) == "CWFETCH1 " + remote
                            reply(dict(status="PASS", bytes=len(PAYLOAD),
                                       sha256="0" * 64 if mode == "bad-hash" else DIGEST))
                            conn.sendall(PAYLOAD if mode in ("ok", "bad-hash") else PAYLOAD[:49152])
                        if mode.startswith("reset"):
                            # Immediate RST; WinSock's linger fields are unsigned shorts.
                            fmt = "HH" if sys.platform == "win32" else "ii"
                            conn.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack(fmt, 1, 0))
        except BaseException as exc:
            errors.append(exc)

    thread = threading.Thread(target=serve, daemon=True)
    thread.start()
    return port, thread, errors, calls


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", required=True)
    ap.add_argument("--powershell", required=True)
    ap.add_argument("--tool-dir")
    ap.add_argument("--usb-selectors-only", action="store_true")
    args = ap.parse_args()
    repo = Path(args.repo).resolve()
    tool_dir = Path(args.tool_dir) if args.tool_dir else repo / "tools"
    sys.path.insert(0, str(tool_dir))
    import new_player_fixtures as fixtures
    from unittest import mock

    if args.usb_selectors_only:
        test_usb_selectors(fixtures, tool_dir, args.powershell)
        return
    cases = [
        (["reset-hello", "reset-body", "ok"], True, 2),
        (["reset-body"] * 5, False, 4),
        (["eof-body", "ok"], True, 1),
        (["bad-hash"], False, 0),
    ]
    for client in ("python", "powershell"):
        for device, modes, success, retries in [(d, *c) for d in ("sd", "usb") for c in cases]:
            remote = device + ":/apps/cavex-recrafted/test.bin"
            port, thread, errors, calls = fake_server(modes, remote)
            with TemporaryDirectory() as td:
                dest = Path(td) / "result.bin"
                dest.write_bytes(b"prior verified file")
                if client == "powershell":
                    proc = subprocess.run([
                        args.powershell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                        str(tool_dir / "fetch_wii_stage_file.ps1"), "-WiiHost", "127.0.0.1",
                        "-Port", str(port), "-RemotePath", remote,
                        "-OutFile", str(dest), "-ConnectTimeoutSeconds", "1",
                    ], cwd=repo, capture_output=True, text=True, timeout=45)
                    output = proc.stdout + proc.stderr
                    assert (proc.returncode == 0) == success, output
                    assert dest.read_bytes() == (PAYLOAD if success else b"prior verified file"), output
                    assert list(Path(td).iterdir()) == [dest], "partial file escaped"
                else:
                    original_connect = socket.create_connection
                    def connect(address, timeout):
                        assert address == ("loopback-only", 39019)
                        return original_connect(("127.0.0.1", port), timeout)
                    log = io.StringIO()
                    with mock.patch.object(fixtures.socket, "create_connection", side_effect=connect), redirect_stderr(log):
                        try:
                            data = fixtures.StageTransport("loopback-only").fetch(remote)
                        except (OSError, ValueError) as exc:
                            assert not success, repr(exc)
                        else:
                            assert success and data == PAYLOAD
                    output = log.getvalue()
                # HELLO reset now retries before yielding an authenticated socket;
                # body failures still restart the whole idempotent FETCH.
                handshake_retries = modes.count("reset-hello") if client == "python" else 0
                fetch_retries = retries - handshake_retries
                assert output.count("retrying whole fetch") == fetch_retries, output
                assert output.count("[stage-connect]") == handshake_retries, output
                if fetch_retries:
                    assert "attempt 1/5" in output, output
            thread.join(5)
            assert not thread.is_alive(), (client, modes, output)
            assert not errors, errors
            assert calls == modes, calls
            print(f"PASS {client} {device} {modes}: retries={retries}, success={success}")
    test_usb_selectors(fixtures, tool_dir, args.powershell)
    print(f"PASS identical payload bytes={len(PAYLOAD)} sha256={DIGEST}")


def command_server(commands):
    """One authenticated, loopback-only connection per command/reply/body."""
    listener = socket.socket()
    listener.bind(("127.0.0.1", 0))
    listener.listen(5)
    listener.settimeout(8)
    errors = []
    def serve():
        try:
            with listener:
                for command, reply, body in commands:
                    conn, _ = listener.accept()
                    with conn:
                        conn.settimeout(8)
                        def send(value):
                            conn.sendall((json.dumps(value) + "\n").encode())
                        assert line(conn) == "CWHELLO1"
                        send(dict(status="PASS", capabilities=["put", "fetch", "delete", "saves-list", "saves-hash", "spaced-paths"]))
                        assert line(conn).startswith("CWAUTH1")
                        send(dict(status="PASS"))
                        actual = line(conn)
                        assert actual == command, (actual, command)
                        send(reply)
                        conn.sendall(body)
        except BaseException as exc:
            errors.append(exc)
    thread = threading.Thread(target=serve, daemon=True)
    thread.start()
    return listener.getsockname()[1], thread, errors


def finish(thread, errors):
    thread.join(10)
    assert not thread.is_alive(), "fake server still waiting for command"
    assert not errors, errors


def test_usb_selectors(fixtures, tool_dir, powershell):
    from unittest import mock
    root = "usb:/apps/cavex-recrafted/saves"
    transport = fixtures.StageTransport("loopback-only", device="usb")
    replies = [
        (f"CWSAVES1 {root} 0 256 plain", dict(status="PASS", root_abs=root, offset=0,
            trailer_status="PASS", stat_failed=0, total=0, all_fnv1a="0", entries=[], count=0, next=-1), b""),
        (f"CWSAVES1 {root} 0 1 tree", dict(status="PASS", root_abs=root, mode="tree",
            trailer_status="PASS", entries=[], count=0), b""),
        (f"CWSAVES1 {root} 0 1 hash 576f726c64", dict(status="PASS", root_abs=root,
            name_hex="576f726c64", files=[], count=0), b""),
        ("CWFETCH1 usb:/config.json", dict(status="FAIL", reason="device_missing"), b""),
        (f"CWSAVES1 {root} 0 1 tree", dict(status="FAIL", reason="root_missing"), b""),
    ]
    port, thread, errors = command_server(replies)
    original = socket.create_connection
    def connect(address, timeout):
        assert address == ("loopback-only", 39019)
        return original(("127.0.0.1", port), timeout)
    with mock.patch.object(fixtures.socket, "create_connection", side_effect=connect):
        assert transport.worlds() == set()
        assert transport.saves_tree() == {}
        assert transport.hashes("World") == {}
        for action, reason in ((lambda: transport.fetch("usb:/config.json"), "device_missing"),
                               (transport.saves_tree, "root_missing")):
            try:
                action()
            except ValueError as exc:
                assert reason in str(exc), exc
            else:
                raise AssertionError("missing storage accepted")
    finish(thread, errors)
    print("PASS Python USB list/tree/hash; missing storage stays a refusal")

    for collector in (False, True):
        with TemporaryDirectory() as td:
            out = Path(td)
            report_paths = ["cw_boot_trace.txt", "hang_report.txt", "fault_report.txt", "fbguard_report.txt",
                            "diagnostics/hang_report_2.txt", "cw_tel_trace.txt"]
            files = [dict(path="usb:/apps/cavex-recrafted/" + name, exists=True,
                          bytes=3, sha256=hashlib.sha256(b"usb").hexdigest()) for name in report_paths]
            commands = [("CWMANIFEST1 usb", dict(status="PASS", files=files), b"")]
            commands += [("CWFETCH1 " + entry["path"], dict(status="PASS", bytes=3, sha256=entry["sha256"]), b"usb")
                         for entry in files]
            port, thread, errors = command_server(commands)
            script = "collect_staged_wii.ps1" if collector else "get_wii_stage_manifest.ps1"
            cmd = [powershell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(tool_dir / script),
                   "-WiiHost", "127.0.0.1", "-Argv0", "usb:/apps/cavex-recrafted/boot.dol"]
            if collector:
                # Stub only telemetry, so the production wrapper still selects and fetches reports.
                # The stub must be a native program for the host: on Linux a .cmd file is
                # not executable, so pwsh hands it to the desktop opener (UseShellExecute,
                # xdg-open) instead of running it: it fails at once without xdg-open and
                # hung the GitHub ubuntu-26.04 runner into the 40 s timeout (2026-12-01).
                if os.name == "nt":
                    stub = out / "no-telemetry.cmd"
                    stub.write_text("@exit /b 0\n")
                else:
                    stub = out / "no-telemetry"
                    stub.write_text("#!/bin/sh\nexit 0\n")
                    stub.chmod(0o755)
                cmd += ["-StagePort", str(port), "-StageReportConnectTimeoutSeconds", "1", "-OutRoot", str(out),
                        "-RunId", "usbread-fake", "-ExpectedBuild", "usbread-fake", "-Python", str(stub)]
                reports = out / "stage_mailbox"
            else:
                reports = out / "reports"
                cmd += ["-Port", str(port), "-ConnectTimeoutSeconds", "1", "-OutFile", str(out / "manifest.json"),
                        "-ReportsDirectory", str(reports)]
            proc = subprocess.run(cmd, capture_output=True, text=True, timeout=40)
            output = proc.stdout + proc.stderr
            if collector:
                assert proc.returncode != 0 and "collector exited without PASS.json or FAIL.json" in output, output
            else:
                assert proc.returncode == 0, output
            finish(thread, errors)
            assert sorted(p.name for p in reports.glob("*.txt")) == sorted(p.replace("/", "_") for p in report_paths)
            assert all(p.read_bytes() == b"usb" for p in reports.glob("*.txt"))
            print(f"PASS {script} argv0 USB collects all selected-device reports")


if __name__ == "__main__":
    main()
