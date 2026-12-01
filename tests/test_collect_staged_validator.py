#!/usr/bin/env python3
"""Host-side regression for tools/collect_staged_wii.ps1 PASS validation.

This does not prove real Wii telemetry. It proves the staged collector wrapper
does not stop at "PASS.json exists": it runs the shared PASS validator against a
real collector-produced artifact containing last_heartbeat provenance.
"""

from __future__ import annotations

import argparse
import json
import socket
import shutil
import subprocess
import sys
import tempfile
import threading
from pathlib import Path


def run_cmd(cmd: list[str], cwd: Path, timeout: int = 60) -> str:
    proc = subprocess.run(
        cmd,
        cwd=cwd,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=timeout,
    )
    if proc.returncode != 0:
        sys.stderr.write(proc.stdout)
        raise AssertionError(f"command failed with exit {proc.returncode}: {cmd}")
    return proc.stdout


def start_telemetry_server(run_id: str, build_id: str, heartbeats: int = 50):
    ready: list[int] = []
    errors: list[BaseException] = []

    def send_event(conn: socket.socket, event: dict) -> None:
        conn.sendall((json.dumps(event, separators=(",", ":")) + "\n").encode("utf-8"))

    def server() -> None:
        try:
            with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
                s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                s.bind(("127.0.0.1", 0))
                s.listen(1)
                s.settimeout(30)
                ready.append(s.getsockname()[1])
                conn, _addr = s.accept()
                with conn:
                    for tick in range(1, heartbeats + 1):
                        send_event(
                            conn,
                            {
                                "event": "heartbeat",
                                "run_id": run_id,
                                "profile": "heartbeat_selftest",
                                "build_id": build_id,
                                "tick": tick,
                                "up_ms": tick * 1000,
                                "fps": 60.0,
                                "srv_rt_us": tick,
                                "srv_wt_us": tick + 1,
                                "oom": 0,
                                "mesh_trunc": 0,
                                "wd_main": 0,
                                "wd_srv": 0,
                                "wd_worker": 0,
                                "world_loaded": True,
                            },
                        )
                    # hw_telemetry.c (Wii) emits a final mem2_census after
                    # the last work and just before profile_done; the
                    # collector requires it for CENSUS_COMPLETION_PROFILES
                    # (heartbeat_selftest included, d78de812f).
                    send_event(
                        conn,
                        {
                            "event": "mem2_census",
                            "run_id": run_id,
                            "profile": "heartbeat_selftest",
                            "build_id": build_id,
                            "up_ms": heartbeats * 1000 + 1,
                            "mem2_refusals": 0,
                        },
                    )
                    send_event(
                        conn,
                        {
                            "event": "profile_done",
                            "run_id": run_id,
                            "profile": "heartbeat_selftest",
                            "status": "ok",
                        },
                    )
        except BaseException as exc:
            errors.append(exc)

    thread = threading.Thread(target=server, daemon=True)
    thread.start()
    while not ready and thread.is_alive():
        thread.join(0.01)
    if not ready:
        raise AssertionError("telemetry mock did not bind")
    return ready[0], thread, errors


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", required=True)
    ap.add_argument("--powershell", required=True)
    args = ap.parse_args()

    repo = Path(args.repo).resolve()
    run_id = "collect_validator_mock"
    build_id = "abc1234_01.02"  # Explicit mock artifact identity, independent of checkout.
    with tempfile.TemporaryDirectory() as td:
        for script in ("collect_staged_wii.ps1", "run_staged_wii_hardware.ps1"):
            for missing in ([], ["-ExpectedBuild", " "]):
                out = Path(td) / script
                artifact = (["-DolPath", str(Path(td) / "absent.dol")]
                            if script.startswith("run_") else [])
                proc = subprocess.run([
                    args.powershell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                    str(repo / "tools" / script), "-WiiHost", "127.0.0.1",
                    "-RunId", run_id, "-OutRoot", str(out), *artifact, *missing,
                ], cwd=repo, capture_output=True, text=True, timeout=15)
                assert proc.returncode != 0, proc.stdout + proc.stderr
                assert "-ExpectedBuild is required" in proc.stderr, proc.stderr
                assert not out.exists(), "missing identity must refuse before side effects"
        # Execute the runner's actual preflight through identity resolution only.
        # The remaining runner includes rig I/O, which this test never executes.
        runner = (repo / "tools/run_staged_wii_hardware.ps1").read_text()
        preflight = Path(td) / "preflight.ps1"
        shutil.copyfile(repo / "tools/soak_options.ps1", preflight.parent / "soak_options.ps1")
        preflight.write_text(runner[:runner.index("if($StageMailboxConnectTimeoutSeconds -le 0)")]
                             + '\nWrite-Output "RESOLVED=$ExpectedBuild"\n')
        dol = Path(td) / "selected.dol"
        for ids, expected in (([], None), (["123abcd_02.03"], "123abcd_02.03"),
                              (["123abcd_02.03"] * 2, "123abcd_02.03"),
                              (["123abcd_02.03", "abc1234_01.02"], None)):
            dol.write_bytes(b"".join(b"CaveWii (impl. B1.7.3) " + s.encode() + b"\0" for s in ids))
            proc = subprocess.run([
                args.powershell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                str(preflight), "-WiiHost", "127.0.0.1", "-DolPath", str(dol),
            ], capture_output=True, text=True, timeout=15)
            assert (proc.returncode == 0) == (expected is not None), proc.stdout + proc.stderr
            if expected:
                assert f"RESOLVED={expected}" in proc.stdout, proc.stdout
    port, thread, errors = start_telemetry_server(run_id, build_id)

    with tempfile.TemporaryDirectory() as td:
        out_root = Path(td) / "run"
        output = run_cmd(
            [
                args.powershell,
                "-NoProfile",
                "-ExecutionPolicy",
                "Bypass",
                "-File",
                "tools/collect_staged_wii.ps1",
                "-ExpectedBuild",
                build_id,
                "-Python",
                sys.executable,
                "-WiiHost",
                "127.0.0.1",
                "-RunId",
                run_id,
                "-Profile",
                "heartbeat_selftest",
                "-TelemetryPort",
                str(port),
                "-ConnectTimeout",
                "5",
                "-OutRoot",
                str(out_root),
            ],
            repo,
            timeout=90,
        )
        thread.join(5)
        if thread.is_alive():
            raise AssertionError("telemetry mock did not exit")
        if errors:
            raise errors[0]

        pass_json = json.loads((out_root / "PASS.json").read_text(encoding="utf-8"))
        assert pass_json["last_heartbeat"]["event"] == "heartbeat"
        assert pass_json["last_heartbeat"]["build_id"] == build_id
        assert "[PASS-VALIDATED]" in output, output
        assert "[PASS]" in output, output

    port, thread, errors = start_telemetry_server(run_id, "def5678_04.05")
    with tempfile.TemporaryDirectory() as td:
        proc = subprocess.run([
            args.powershell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
            str(repo / "tools/collect_staged_wii.ps1"), "-WiiHost", "127.0.0.1",
            "-RunId", run_id, "-ExpectedBuild", build_id, "-OutRoot", td,
            "-TelemetryPort", str(port), "-ConnectTimeout", "5", "-Python", sys.executable,
        ], cwd=repo, capture_output=True, text=True, timeout=30)
        assert proc.returncode != 0, proc.stdout + proc.stderr
        failure = json.loads((Path(td) / "FAIL.json").read_text())
        assert failure["failure_class"] == "build_mismatch", failure
        assert not (Path(td) / "PASS.json").exists()
    thread.join(5)
    assert not thread.is_alive()
    assert all(isinstance(e, (BrokenPipeError, ConnectionResetError)) for e in errors), errors

    print("PASS test_collect_staged_validator")
    return 0


if __name__ == "__main__":
    sys.exit(main())
