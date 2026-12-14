#!/usr/bin/env python3
"""RED->GREEN regression tests for PowerShell safety-net scripts:
  1. tools/cwbuild.ps1 (docs/audit_2026-12-04.md §1.2):
     Assert-DiskFloor must exit non-zero (5) when C: (40 GB) or D: (50 GB)
     is below its safety floor -- never swallow Write-Error inside try/catch
     under $ErrorActionPreference = 'Stop'.
  2. tools/run_wii_master_stress.ps1 (docs/audit_2026-12-04.md §1.4):
     Read-ScorecardRow must NEVER score PASS when ExitCode != 0 (even if a
     stale/pre-existing PASS.json is in RunDir) and must NEVER score PASS
     when ExitCode == 0 with no PASS.json artifact present.
"""

import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

REPO = pathlib.Path(__file__).resolve().parent.parent


def _ps_exe() -> str:
    for name in ("powershell.exe", "powershell", "pwsh"):
        found = shutil.which(name)
        if found:
            return found
    raise RuntimeError("No PowerShell executable found")


def _extract_ps_function(text: str, name: str) -> str:
    pattern = re.compile(
        rf"^function\s+{re.escape(name)}\s*\{{.*?^\}}",
        re.MULTILINE | re.DOTALL,
    )
    m = pattern.search(text)
    if not m:
        raise AssertionError(f"Could not find PowerShell function {name}")
    return m.group(0)


def _run_ps_script(body: str) -> subprocess.CompletedProcess:
    with tempfile.NamedTemporaryFile(
        mode="w", suffix=".ps1", delete=False, encoding="utf-8"
    ) as tf:
        tf.write(body)
        script_path = tf.name
    try:
        return subprocess.run(
            [_ps_exe(), "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", script_path],
            capture_output=True,
            text=True,
            timeout=30,
        )
    finally:
        try:
            os.unlink(script_path)
        except OSError:
            pass


def test_cwbuild_disk_floor_enforced() -> None:
    src = (REPO / "tools" / "cwbuild.ps1").read_text(encoding="utf-8")
    assert "$ErrorActionPreference = 'Stop'" in src

    # Extract Assert-DiskFloor (and any helper it calls, e.g., Get-DriveFreeGB)
    helpers = []
    if re.search(r"^function\s+Get-DriveFreeGB\b", src, re.MULTILINE):
        helpers.append(_extract_ps_function(src, "Get-DriveFreeGB"))
    fn = _extract_ps_function(src, "Assert-DiskFloor")

    # Case A: C: floor set above any realistic drive free space -> MUST exit 5!
    fn_low_c = re.sub(r"\b40\.0\b", "9999999.0", fn)
    assert fn_low_c != fn, "Assert-DiskFloor must contain 40.0 GB floor for C:"
    script_c = "\n".join([
        "$ErrorActionPreference = 'Stop'",
        "$ForceDisk = $false",
        "$env:CW_SKIP_DISK_GUARD = ''",
        *helpers,
        fn_low_c,
        "Assert-DiskFloor",
        "Write-Output 'REACHED_PAST_GUARD'",
    ])
    res_c = _run_ps_script(script_c)
    assert res_c.returncode == 5, (
        f"Expected cwbuild Assert-DiskFloor C: failure exit 5, got rc={res_c.returncode}\n"
        f"stdout={res_c.stdout!r}\nstderr={res_c.stderr!r}"
    )
    assert "REACHED_PAST_GUARD" not in res_c.stdout, (
        "Assert-DiskFloor swallowed error and continued past guard!"
    )

    # Case B: D: floor (50 GB) enforced too when D: exists
    assert "50.0" in fn, "Assert-DiskFloor must enforce 50.0 GB floor for D: (AGENTS.md §7)"
    if pathlib.Path("D:/").exists():
        fn_low_d = re.sub(r"\b50\.0\b", "9999999.0", fn)
        script_d = "\n".join([
            "$ErrorActionPreference = 'Stop'",
            "$ForceDisk = $false",
            "$env:CW_SKIP_DISK_GUARD = ''",
            *helpers,
            fn_low_d,
            "Assert-DiskFloor",
            "Write-Output 'REACHED_PAST_GUARD'",
        ])
        res_d = _run_ps_script(script_d)
        assert res_d.returncode == 5, (
            f"Expected cwbuild Assert-DiskFloor D: failure exit 5, got rc={res_d.returncode}\n"
            f"stdout={res_d.stdout!r}\nstderr={res_d.stderr!r}"
        )
        assert "REACHED_PAST_GUARD" not in res_d.stdout


def test_master_stress_scorecard_exit_code_precedence() -> None:
    src = (REPO / "tools" / "run_wii_master_stress.ps1").read_text(encoding="utf-8")
    fn_fmt = _extract_ps_function(src, "Format-Val")
    fn_read = _extract_ps_function(src, "Read-ScorecardRow")

    with tempfile.TemporaryDirectory(prefix="cw_sc_test_") as td:
        td_path = pathlib.Path(td)
        pass_dir = td_path / "has_pass"
        pass_dir.mkdir()
        (pass_dir / "PASS.json").write_text(
            json.dumps({"status": "PASS", "stress_health": {"mem1_free_min_kb": 6000}}),
            encoding="utf-8",
        )
        empty_dir = td_path / "empty"
        empty_dir.mkdir()

        script = "\n".join([
            "$ErrorActionPreference = 'Stop'",
            fn_fmt,
            fn_read,
            f"$r1 = Read-ScorecardRow -Job @{{Suite='s';Name='p'}} -RunDir '{pass_dir}' -ExitCode 1",
            f"$r2 = Read-ScorecardRow -Job @{{Suite='s';Name='p'}} -RunDir '{empty_dir}' -ExitCode 0",
            f"$r3 = Read-ScorecardRow -Job @{{Suite='s';Name='p'}} -RunDir '{pass_dir}' -ExitCode 0 -ReturnGradeStatus 'PASS'",
            f"$r4 = Read-ScorecardRow -Job @{{Suite='s';Name='p'}} -RunDir '{pass_dir}' -ExitCode 0 -ReturnGradeStatus 'FAIL'",
            "@($r1, $r2, $r3, $r4) | ConvertTo-Json -Depth 4",
        ])
        res = _run_ps_script(script)
        assert res.returncode == 0, f"PS failed: {res.stderr}"
        rows = json.loads(res.stdout)
        r1, r2, r3, r4 = rows

        assert r1["Verdict"] != "PASS", (
            f"Case 1: ExitCode=1 with PASS.json must NOT score PASS! got {r1}"
        )
        assert r2["Verdict"] != "PASS", (
            f"Case 2: ExitCode=0 with NO artifact must NOT score PASS! got {r2}"
        )
        assert r3["Verdict"] == "PASS", (
            f"Case 3: ExitCode=0 with PASS.json + ReturnGrade=PASS should PASS! got {r3}"
        )
        assert r4["Verdict"] == "FAIL(RETURN)", (
            f"Case 4: ReturnGrade=FAIL must override PASS! got {r4}"
        )


def main() -> int:
    if sys.platform != "win32":
        print("test_script_safety_nets: skipped (PowerShell tests are win32-only)")
        return 0
    failures = 0
    for fn in (test_cwbuild_disk_floor_enforced, test_master_stress_scorecard_exit_code_precedence):
        try:
            fn()
            print(f"  PASS {fn.__name__}")
        except AssertionError as e:
            print(f"  FAIL {fn.__name__}: {e}")
            failures += 1
    if failures:
        print(f"test_script_safety_nets: {failures} FAILED")
        return 1
    print("test_script_safety_nets: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
