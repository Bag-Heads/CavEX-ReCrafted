#!/usr/bin/env python3
"""Audit 2026-12-07 Section 11 behavioral & tooling regression tests:
- R1 (DOL gate): tools/make_release.sh hard-refuses any DOL containing
  --cw-ota-test-key or --cw-ota-auto-apply (even under --skip-objdump-gate-for-tests),
  and accepts a clean DOL.
- R1 (ELF gate, NO --skip-objdump-gate-for-tests): tools/make_release.sh's
  readelf gate under `set -o pipefail` with >150 KB symbol table output
  hard-refuses BOTH LTO-mangled `s_rig_pubkey.lto_priv.0` AND non-LTO
  `update_check_net_set_rig_pubkey`, while accepting a clean large symbol table.
- R1: Makefile CW_TEST_PROFILES=0 ota-rig-gate fails closed on missing readelf
  and checks LTO + non-LTO symbols; tools/cwbuild.ps1 exposes wii-public.
- S3: tools/stage_wii_dol.ps1 auto-provisions mp.username for all 7 unattended
  MP profiles (including mp_connect_smoke, mp_lan_walk_10m, mp_reconnect_soak).
- S4 (behavioral PowerShell test): Test-CwWatchdogInjectHangReport in
  tools/cw_saves_common.ps1 matches ONLY depth-1 sibling runs whose PASS.json
  proves profile=="watchdog_inject" and watchdog_dump.txt has the same boot ID,
  NEVER matching a real game hang from split_dims_6m or nested depth-2 dirs.
"""
from __future__ import annotations

import argparse
import importlib.util
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def load_make_release_helper(repo: Path):
    spec = importlib.util.spec_from_file_location(
        "test_make_release_mod", repo / "tests" / "test_make_release.py"
    )
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def run_make_release(
    repo_scratch: Path,
    dol: Path,
    elf: Path,
    out_dir: Path,
    bash: str,
    *,
    skip_objdump: bool = True,
    devkitppc: Path | None = None,
):
    cmd = [
        bash,
        str(repo_scratch / "tools" / "make_release.sh"),
        "--repo",
        str(repo_scratch),
        "--commit",
        "HEAD",
        "--dol",
        str(dol),
        "--elf",
        str(elf),
        "--out",
        str(out_dir),
        "--allow-uncertified",
    ]
    if skip_objdump:
        cmd.append("--skip-objdump-gate-for-tests")
    if devkitppc is not None:
        cmd.extend(["--devkitppc", str(devkitppc)])
    return subprocess.run(
        cmd,
        cwd=repo_scratch,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=120,
    )


def make_mock_devkitppc(root: Path) -> Path:
    """Create a mock --devkitppc dir whose powerpc-eabi-objdump passes the
    256 KB KERNEL_HEAP gate and whose powerpc-eabi-readelf emits >150 KB of
    symbols (exercising pipefail + large-stdout handling) plus whatever extra
    symbol lines are stored in the fake ELF file."""
    dkp = root / "mock_devkitppc"
    bindir = dkp / "bin"
    bindir.mkdir(parents=True)

    objdump = bindir / "powerpc-eabi-objdump"
    objdump.write_text(
        "#!/usr/bin/env bash\n"
        "echo '80004000: 3c 60 00 04 lis r3,4'\n"
        "echo '80004004: 48 00 00 10 bl 80004014 <__lwp_wkspace_init>'\n",
        encoding="utf-8",
        newline="\n",
    )
    objdump.chmod(0o755)

    readelf = bindir / "powerpc-eabi-readelf"
    readelf.write_text(
        "#!/usr/bin/env bash\n"
        "case \"$1\" in\n"
        "  -h) exit 0 ;;\n"
        "  -SW) echo '  [ 1] .text PROGBITS 80004000 000100 010000 00 AX 0 0 4'; exit 0 ;;\n"
        "  -sW)\n"
        "    cat \"$2\"\n"
        "    i=0\n"
        "    while [ $i -lt 2500 ]; do\n"
        "      printf '  %4d: 80010000    16 FUNC    LOCAL  DEFAULT    1 dummy_padding_symbol_%05d\\n' \"$i\" \"$i\"\n"
        "      i=$((i + 1))\n"
        "    done\n"
        "    exit 0 ;;\n"
        "  *) exit 1 ;;\n"
        "esac\n",
        encoding="utf-8",
        newline="\n",
    )
    readelf.chmod(0o755)
    return dkp


def test_s4_watchdog_classifier(repo: Path, tmp: Path) -> None:
    pwsh = shutil.which("powershell") or shutil.which("pwsh")
    if not pwsh:
        if sys.platform != "win32":
            print("test_public_ota_gate: skipping S4 PowerShell check on non-Windows host without pwsh")
            return
        raise AssertionError("powershell/pwsh not found in PATH on Windows")

    runs = tmp / "runs_s4"
    runs.mkdir()

    # Sibling 1: real game hang on split_dims_6m (MUST NOT match!).
    real_hang = runs / "split_dims_real"
    real_hang.mkdir()
    (real_hang / "watchdog_dump.txt").write_text("boot=aaaa1111 phase=TICK\n", encoding="utf-8")
    (real_hang / "PASS.json").write_text(json.dumps({"profile": "split_dims_6m"}), encoding="utf-8")

    # Sibling 2: genuine watchdog_inject run (MUST match!).
    inj_run = runs / "wd_inject_ok"
    inj_run.mkdir()
    (inj_run / "watchdog_dump.txt").write_text("boot=bbbb2222 phase=INJECT\n", encoding="utf-8")
    (inj_run / "PASS.json").write_text(json.dumps({"profile": "watchdog_inject"}), encoding="utf-8")

    # Depth-2 nested dir with watchdog_inject (MUST NOT match — depth-1 bound!).
    nested = runs / "sub" / "wd_nested"
    nested.mkdir(parents=True)
    (nested / "watchdog_dump.txt").write_text("boot=cccc3333 phase=INJECT\n", encoding="utf-8")
    (nested / "PASS.json").write_text(json.dumps({"profile": "watchdog_inject"}), encoding="utf-8")

    ps_script = tmp / "check_s4.ps1"
    common_ps1 = str((repo / "tools" / "cw_saves_common.ps1").resolve())
    ps_script.write_text(
        f". '{common_ps1}'\n"
        f"$r1 = Test-CwWatchdogInjectHangReport -HangText 'boot=aaaa1111 hang=1' -RunsParent '{runs}'\n"
        f"if($null -ne $r1) {{ throw \"FAIL: real split_dims_6m hang matched as injected ($r1)\" }}\n"
        f"$r2 = Test-CwWatchdogInjectHangReport -HangText 'boot=bbbb2222 hang=1' -RunsParent '{runs}'\n"
        f"if($r2 -ne 'bbbb2222') {{ throw \"FAIL: watchdog_inject run did not match ($r2)\" }}\n"
        f"$r3 = Test-CwWatchdogInjectHangReport -HangText 'boot=cccc3333 hang=1' -RunsParent '{runs}'\n"
        f"if($null -ne $r3) {{ throw \"FAIL: depth-2 nested dir matched ($r3)\" }}\n"
        f"Write-Host 'S4_CLASSIFIER_OK'\n",
        encoding="utf-8",
    )
    res = subprocess.run(
        [pwsh, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(ps_script)],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=60,
    )
    assert res.returncode == 0 and "S4_CLASSIFIER_OK" in res.stdout, (
        f"S4 PowerShell classifier test failed (rc={res.returncode}):\n{res.stdout}"
    )


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", required=True)
    args = ap.parse_args()
    repo = Path(args.repo).resolve()

    bash = shutil.which("bash")
    assert bash, "bash not found in PATH"

    helper = load_make_release_helper(repo)

    with tempfile.TemporaryDirectory(prefix="cw_pub_ota_gate_") as td:
        tmp = Path(td)
        scratch = helper.build_scratch_repo(repo, tmp)
        fake_elf = tmp / "CaveWii_v2.elf"
        fake_elf.write_bytes(b"\x7fELF" + b"\x00" * 64)

        # 1. DOL containing --cw-ota-test-key MUST fail closed (exit 4).
        (tmp / "case_key").mkdir()
        dol_key = tmp / "case_key" / "CaveWii_v2.dol"
        dol_key.write_bytes(b"FAKE_DOL_HEADER" + b"\x00--cw-ota-test-key\x00" + b"\x00" * 64)
        res_key = run_make_release(scratch, dol_key, fake_elf, tmp / "out_key", bash)
        assert res_key.returncode == 4, (
            f"expected rc 4 for --cw-ota-test-key DOL, got {res_key.returncode}:\n{res_key.stdout}"
        )
        assert "ota-rig" in res_key.stdout and "--cw-ota-test-key" in res_key.stdout, (
            f"expected ota-rig diagnostic, got:\n{res_key.stdout}"
        )

        # 2. DOL containing --cw-ota-auto-apply MUST fail closed (exit 4).
        (tmp / "case_auto").mkdir()
        dol_auto = tmp / "case_auto" / "CaveWii_v2.dol"
        dol_auto.write_bytes(b"FAKE_DOL_HEADER" + b"\x00--cw-ota-auto-apply\x00" + b"\x00" * 64)
        res_auto = run_make_release(scratch, dol_auto, fake_elf, tmp / "out_auto", bash)
        assert res_auto.returncode == 4, (
            f"expected rc 4 for --cw-ota-auto-apply DOL, got {res_auto.returncode}:\n{res_auto.stdout}"
        )
        assert "ota-rig" in res_auto.stdout and "--cw-ota-auto-apply" in res_auto.stdout, (
            f"expected ota-rig diagnostic, got:\n{res_auto.stdout}"
        )

        # 3. Clean DOL MUST pass the ota-rig gate and package cleanly.
        (tmp / "case_clean").mkdir()
        dol_clean = tmp / "case_clean" / "CaveWii_v2.dol"
        dol_clean.write_bytes(b"FAKE_PUBLIC_DOL_CLEAN_PAYLOAD" + b"\x00" * 64)
        res_clean = run_make_release(scratch, dol_clean, fake_elf, tmp / "out_clean", bash)
        assert res_clean.returncode == 0, (
            f"expected rc 0 for clean DOL, got {res_clean.returncode}:\n{res_clean.stdout}"
        )

        # 4. Real ELF gate (WITHOUT --skip-objdump-gate-for-tests) with >150 KB
        #    readelf output under pipefail: catches LTO s_rig_pubkey.lto_priv.0
        #    AND non-LTO update_check_net_set_rig_pubkey, accepts clean ELF.
        mock_dkp = make_mock_devkitppc(tmp)

        elf_lto = tmp / "elf_lto_tainted.elf"
        elf_lto.write_text(
            "    1: 80020000    32 OBJECT  LOCAL  DEFAULT   12 s_rig_pubkey.lto_priv.0\n",
            encoding="utf-8",
            newline="\n",
        )
        res_lto = run_make_release(
            scratch, dol_clean, elf_lto, tmp / "out_elf_lto", bash,
            skip_objdump=False, devkitppc=mock_dkp,
        )
        assert res_lto.returncode == 4, (
            f"expected rc 4 for LTO s_rig_pubkey.lto_priv.0 ELF, got {res_lto.returncode}:\n{res_lto.stdout}"
        )
        assert "ota-rig gate" in res_lto.stdout, f"expected ota-rig ELF failure:\n{res_lto.stdout}"

        elf_nonlto = tmp / "elf_nonlto_tainted.elf"
        elf_nonlto.write_text(
            "    1: 80020000    64 FUNC    GLOBAL DEFAULT    1 update_check_net_set_rig_pubkey\n",
            encoding="utf-8",
            newline="\n",
        )
        res_nonlto = run_make_release(
            scratch, dol_clean, elf_nonlto, tmp / "out_elf_nonlto", bash,
            skip_objdump=False, devkitppc=mock_dkp,
        )
        assert res_nonlto.returncode == 4, (
            f"expected rc 4 for non-LTO update_check_net_set_rig_pubkey ELF, got {res_nonlto.returncode}:\n{res_nonlto.stdout}"
        )

        elf_clean = tmp / "elf_clean.elf"
        elf_clean.write_text(
            "    1: 80020000    64 FUNC    GLOBAL DEFAULT    1 update_check_net_poll\n",
            encoding="utf-8",
            newline="\n",
        )
        res_elf_ok = run_make_release(
            scratch, dol_clean, elf_clean, tmp / "out_elf_clean", bash,
            skip_objdump=False, devkitppc=mock_dkp,
        )
        assert res_elf_ok.returncode == 0 and "ota-rig ELF gate PASSED" in res_elf_ok.stdout, (
            f"expected rc 0 for clean >150KB ELF, got {res_elf_ok.returncode}:\n{res_elf_ok.stdout}"
        )

        # 5. Behavioral S4 PowerShell classifier test.
        test_s4_watchdog_classifier(repo, tmp)

    # 6. Verify Makefile ota-rig-gate (LTO + fail-closed) and cwbuild.ps1 wii-public.
    makefile_text = (repo / "Makefile").read_text(encoding="utf-8")
    assert "ifeq ($(CW_TEST_PROFILES),0)" in makefile_text
    assert "s_rig_pubkey" in makefile_text and "update_check_net_(set|clear)_rig_pubkey" in makefile_text
    assert "REFUSED-otarig.dol" in makefile_text

    cwbuild_text = (repo / "tools" / "cwbuild.ps1").read_text(encoding="utf-8")
    assert "'wii-public'" in cwbuild_text and "CW_TEST_PROFILES=0" in cwbuild_text

    # 7. Verify S3: stage_wii_dol.ps1 auto-provisions mp.username for all 7 MP profiles.
    stage_text = (repo / "tools" / "stage_wii_dol.ps1").read_text(encoding="utf-8")
    for prof in (
        "mp_connect_smoke",
        "mp_chat_login_3m",
        "mp_chat_chord_1m",
        "mp_play_10m",
        "mp_pause_menu_3m",
        "mp_lan_walk_10m",
        "mp_reconnect_soak",
    ):
        assert f'"{prof}"' in stage_text, f"stage_wii_dol.ps1 missing {prof} in auto-username list"

    # 8. Verify S4 runner wires Test-CwWatchdogInjectHangReport + Invoke-CwStageDelete.
    runner_text = (repo / "tools" / "run_staged_wii_hardware.ps1").read_text(encoding="utf-8")
    assert "Test-CwWatchdogInjectHangReport" in runner_text
    assert "Invoke-CwStageDelete" in runner_text

    print("test_public_ota_gate: PASS (all R1 DOL+LTO-ELF, S3, S4 behavioral gates verified)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
