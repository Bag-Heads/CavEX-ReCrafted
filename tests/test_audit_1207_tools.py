#!/usr/bin/env python3
"""RED->GREEN regression tests for docs/audit_2026-12-07.md tool fixes:
  1. tools/sign_update_manifest.py validate_dol_header():
     rejects overlapping loaded sections and overlapping BSS (parity with
     fwd_device.c:142,160 and update_dol_header_valid()), accepts adjacent.
  2. tools/split_dims_return_grade.py grade_admissions() (W16):
     missing or non-integer `lost` counter in any admit_diag row MUST fail
     closed with failure_class == 'missing_admit_lost' (never default to 0).
  3. tools/cwbuild.ps1 Assert-DiskFloor (W16, Win32):
     - unreadable/missing C: free space ($null) MUST fail closed with exit 5;
     - CW_SKIP_DISK_GUARD=1 MUST emit a visible WARNING to stderr (never silent).
"""

import copy
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile

REPO = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))

import sign_update_manifest as signer  # noqa: E402
import split_dims_return_grade as grader  # noqa: E402


def _make_dol_hdr(
    text0=(0x100, 0x80004000, 0x1000),
    data0=(0x1100, 0x80005000, 0x0800),
    bss=(0x80005800, 0x0800),
    entry=0x80004000,
) -> bytes:
    hdr = bytearray(256)
    struct.pack_into(">I", hdr, 0x00, text0[0])
    struct.pack_into(">I", hdr, 0x48, text0[1])
    struct.pack_into(">I", hdr, 0x90, text0[2])
    struct.pack_into(">I", hdr, 7 * 4, data0[0])
    struct.pack_into(">I", hdr, 0x48 + 7 * 4, data0[1])
    struct.pack_into(">I", hdr, 0x90 + 7 * 4, data0[2])
    struct.pack_into(">I", hdr, 0xD8, bss[0])
    struct.pack_into(">I", hdr, 0xDC, bss[1])
    struct.pack_into(">I", hdr, 0xE0, entry)
    return bytes(hdr)


def test_signer_rejects_overlapping_dol_sections() -> None:
    file_size = 0x2000

    ok, why = signer.validate_dol_header(_make_dol_hdr(), file_size)
    assert ok, f"adjacent non-overlapping DOL should pass, got: {why}"

    ok, why = signer.validate_dol_header(
        _make_dol_hdr(data0=(0x1100, 0x80004FFC, 0x0800)), file_size
    )
    assert not ok and "overlaps" in why, f"expected section overlap rejection, got ({ok}, {why!r})"

    ok, why = signer.validate_dol_header(
        _make_dol_hdr(bss=(0x800057FC, 0x0800)), file_size
    )
    assert not ok and "overlaps" in why, f"expected BSS overlap rejection, got ({ok}, {why!r})"

    ok, why = signer.validate_dol_header(
        _make_dol_hdr(bss=(0x80004200, 0x0100)), file_size
    )
    assert not ok and "overlaps" in why, f"expected BSS-in-text overlap rejection, got ({ok}, {why!r})"


def test_split_dims_grade_fails_closed_on_missing_lost() -> None:
    fixture = REPO / "tests/fixtures/portal_return/r5_b16_gap_dims1.thin.ndjson"
    base, bad = grader.load_tape(fixture)
    assert bad == 0

    # Control: valid tape passes.
    v_ok = grader.grade(copy.deepcopy(base), 0, "order1")
    assert v_ok["status"] == "PASS", f"control tape should pass: {v_ok}"

    # Case 1: omit `lost` from one admit_diag row -> MUST fail closed.
    t_missing = copy.deepcopy(base)
    admit_rows = [e for e in t_missing if e.get("event") == "admit_diag"]
    assert admit_rows
    del admit_rows[0]["lost"]
    v_miss = grader.grade(t_missing, 0, "order1")
    assert v_miss["status"] == "FAIL", f"missing lost must FAIL, got {v_miss}"
    assert v_miss["failure_class"] == "missing_admit_lost", (
        f"expected failure_class=missing_admit_lost, got {v_miss['failure_class']!r}"
    )

    # Case 2: non-integer `lost` (None / bool / string) -> MUST fail closed.
    for bad_val in (None, True, "0"):
        t_bad = copy.deepcopy(base)
        row = next(e for e in t_bad if e.get("event") == "admit_diag")
        row["lost"] = bad_val
        v_bad = grader.grade(t_bad, 0, "order1")
        assert v_bad["status"] == "FAIL" and v_bad["failure_class"] == "missing_admit_lost", (
            f"bad lost={bad_val!r} must FAIL missing_admit_lost, got {v_bad}"
        )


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
    assert m, f"Could not find PowerShell function {name}"
    return m.group(0)


def _run_ps(body: str) -> subprocess.CompletedProcess:
    with tempfile.NamedTemporaryFile(
        mode="w", suffix=".ps1", delete=False, encoding="utf-8"
    ) as tf:
        tf.write(body)
        path = tf.name
    try:
        return subprocess.run(
            [_ps_exe(), "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", path],
            capture_output=True,
            text=True,
            timeout=30,
        )
    finally:
        try:
            os.unlink(path)
        except OSError:
            pass


def test_cwbuild_disk_guard_fail_closed_and_loud_bypass() -> None:
    if sys.platform != "win32":
        return
    src = (REPO / "tools/cwbuild.ps1").read_text(encoding="utf-8")
    fn = _extract_ps_function(src, "Assert-DiskFloor")

    # Case A: Get-DriveFreeGB returns $null for C: -> MUST exit 5 (fail closed).
    script_null_c = "\n".join([
        "$ErrorActionPreference = 'Stop'",
        "$ForceDisk = $false",
        "$env:CW_SKIP_DISK_GUARD = ''",
        "function Get-DriveFreeGB { param([string]$DriveLetter) return $null }",
        fn,
        "Assert-DiskFloor",
        "Write-Output 'PASSED_NULL_C'",
    ])
    res_null = _run_ps(script_null_c)
    assert res_null.returncode == 5, (
        f"Expected exit 5 on unreadable C:, got rc={res_null.returncode} stderr={res_null.stderr!r}"
    )
    assert "PASSED_NULL_C" not in res_null.stdout

    # Case B: CW_SKIP_DISK_GUARD=1 -> MUST print visible WARNING to stderr.
    script_bypass = "\n".join([
        "$ErrorActionPreference = 'Stop'",
        "$ForceDisk = $false",
        "$env:CW_SKIP_DISK_GUARD = '1'",
        "function Get-DriveFreeGB { param([string]$DriveLetter) return $null }",
        fn,
        "Assert-DiskFloor",
    ])
    res_byp = _run_ps(script_bypass)
    assert res_byp.returncode == 0, f"Bypass should exit 0, got {res_byp.returncode}: {res_byp.stderr}"
    assert "WARNING" in res_byp.stderr and "CW_SKIP_DISK_GUARD=1" in res_byp.stderr, (
        f"Expected visible WARNING on stderr for bypass, got stderr={res_byp.stderr!r}"
    )

    # Case C: -ForceDisk -> MUST print visible WARNING naming -ForceDisk.
    script_force = "\n".join([
        "$ErrorActionPreference = 'Stop'",
        "$ForceDisk = $true",
        "$env:CW_SKIP_DISK_GUARD = ''",
        "function Get-DriveFreeGB { param([string]$DriveLetter) return $null }",
        fn,
        "Assert-DiskFloor",
    ])
    res_force = _run_ps(script_force)
    assert res_force.returncode == 0, f"-ForceDisk should exit 0, got {res_force.returncode}: {res_force.stderr}"
    assert "WARNING" in res_force.stderr and "-ForceDisk" in res_force.stderr, (
        f"Expected visible WARNING for -ForceDisk, got stderr={res_force.stderr!r}"
    )

    # Case D: Present-but-unreadable D: ($null from Get-DriveFreeGB) -> MUST exit 5.
    if pathlib.Path("D:/").exists():
        script_null_d = "\n".join([
            "$ErrorActionPreference = 'Stop'",
            "$ForceDisk = $false",
            "$env:CW_SKIP_DISK_GUARD = ''",
            "function Get-DriveFreeGB { param([string]$DriveLetter) if ($DriveLetter -eq 'C') { return 100.0 } return $null }",
            fn,
            "Assert-DiskFloor",
            "Write-Output 'PASSED_NULL_D'",
        ])
        res_null_d = _run_ps(script_null_d)
        assert res_null_d.returncode == 5, (
            f"Expected exit 5 on unreadable D:, got rc={res_null_d.returncode} stderr={res_null_d.stderr!r}"
        )
        assert "PASSED_NULL_D" not in res_null_d.stdout


def main() -> int:
    for fn in (
        test_signer_rejects_overlapping_dol_sections,
        test_split_dims_grade_fails_closed_on_missing_lost,
        test_cwbuild_disk_guard_fail_closed_and_loud_bypass,
    ):
        fn()
        print(f"  PASS {fn.__name__}")
    print("test_audit_1207_tools: ALL PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
