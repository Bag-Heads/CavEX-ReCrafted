#!/usr/bin/env python3
"""Code Review 2026-12-11 finding 6 & 2026-12-12 follow-up: strict CMake test
inventory & target validation across CMake 3.14+ / 4.x and host platforms.

Verifies:
1. Inventory validation (exact name set on EVERY BUILD_TESTING configure, plus
   strict count check under CAVEWII_REQUIRE_TEST_TOOLS=ON) and build-graph
   target validation run strictly AFTER every add_test() and add_executable()
   in CMakeLists.txt.
2. Synthetic helper tests of cw_build_expected_test_inventory /
   cw_verify_expected_test_inventory across supported full-tool and
   optional-tool configurations, with explicit cmake_minimum_required(VERSION 3.14)
   so CMP0057 (IN_LIST) works cleanly on CMake 3.x as well as 4.x.
3. Actual CTest registrations from the host's real CMake build tree
   (CTestTestfile.cmake + CMakeCache.txt) match cw_build_expected_test_inventory
   with zero missing and zero extra names -- NOT comparing _exp with itself.
4. In a disposable CMake fixture omitting one late route (test_c1split_refusal_6),
   real `cmake` configuration fails closed on inventory mismatch.
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(
    os.environ.get("CW_SOURCE_DIR", "") or Path(__file__).resolve().parent.parent
)


def find_cmake() -> str:
    if os.name == "nt" and Path("C:/msys64/ucrt64/bin/cmake.exe").is_file():
        return "C:/msys64/ucrt64/bin/cmake.exe"
    found = shutil.which("cmake")
    assert found, "cmake executable not found"
    return found


def link_dir(src: Path, dst: Path) -> None:
    if os.name == "nt":
        subprocess.run(
            ["cmd", "/c", "mklink", "/J", str(dst), str(src)],
            check=True,
            capture_output=True,
            text=True,
        )
    else:
        os.symlink(src, dst, target_is_directory=True)


def unlink_dir(dst: Path) -> None:
    if os.name == "nt":
        if dst.exists():
            subprocess.run(
                ["cmd", "/c", "rmdir", str(dst)],
                check=False,
                capture_output=True,
                text=True,
            )
    elif dst.is_symlink():
        dst.unlink()


def parse_cmake_cache(cache_path: Path) -> dict[str, str]:
    out: dict[str, str] = {}
    for line in cache_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line or line.startswith("#") or line.startswith("//"):
            continue
        m = re.match(r"^([^:=]+):[^=]*=(.*)$", line)
        if m:
            out[m.group(1)] = m.group(2)
    return out


def cache_found(cache: dict[str, str], *keys: str) -> str:
    for k in keys:
        v = cache.get(k, "")
        if v and "NOTFOUND" not in v:
            return v
    return ""


def parse_registered_tests(ctest_file: Path) -> list[str]:
    text = ctest_file.read_text(encoding="utf-8", errors="replace")
    # Match both single-config top-level `add_test(foo ...)` and multi-config
    # indented `  add_test(foo ...)` / `add_test(NAME foo ...)` entries,
    # deduplicating across configurations (e.g., Debug/Release in VS/Ninja MC).
    found = re.findall(r"^\s*add_test\((?:NAME\s+)?([^\s\)]+)", text, re.MULTILINE)
    return sorted(set(found))


def detect_build_platform(build_dir: Path, cache: dict[str, str]) -> tuple[bool, bool]:
    """Return (is_win32, is_msvc) from CMakeFiles/*/CMakeCCompiler.cmake and
    CMakeSystem.cmake (where CMake actually persists CMAKE_C_COMPILER_ID, MSVC,
    and CMAKE_SYSTEM_NAME), with fallbacks to CMakeCache.txt."""
    compiler_id = cache.get("CMAKE_C_COMPILER_ID", "")
    system_name = cache.get("CMAKE_SYSTEM_NAME", "")
    msvc_flag: bool | None = None

    cmake_files = build_dir / "CMakeFiles"
    if cmake_files.is_dir():
        for comp_file in sorted(cmake_files.glob("*/CMakeCCompiler.cmake")):
            txt = comp_file.read_text(encoding="utf-8", errors="replace")
            m_id = re.search(r'set\s*\(\s*CMAKE_C_COMPILER_ID\s+"([^"]*)"\s*\)', txt)
            if m_id:
                compiler_id = m_id.group(1)
            m_msvc = re.search(r"set\s*\(\s*MSVC\s+([^\s\)]+)\s*\)", txt)
            if m_msvc:
                msvc_flag = m_msvc.group(1).strip('"').upper() in ("1", "ON", "TRUE")
        for sys_file in sorted(cmake_files.glob("*/CMakeSystem.cmake")):
            txt = sys_file.read_text(encoding="utf-8", errors="replace")
            m_sys = re.search(r'set\s*\(\s*CMAKE_SYSTEM_NAME\s+"([^"]*)"\s*\)', txt)
            if m_sys:
                system_name = m_sys.group(1)

    home_dir = cache.get("CMAKE_HOME_DIRECTORY", "")
    cmake_cmd = cache.get("CMAKE_COMMAND", "")
    if system_name:
        is_win32 = system_name.lower() == "windows"
    else:
        is_win32 = bool(
            re.match(r"^[A-Za-z]:[/\\]", home_dir)
            or cmake_cmd.lower().endswith(".exe")
        )

    c_compiler = cache.get("CMAKE_C_COMPILER", "")
    if msvc_flag is not None:
        is_msvc = msvc_flag
    elif compiler_id:
        is_msvc = compiler_id.upper() == "MSVC"
    else:
        is_msvc = Path(c_compiler).name.lower() in ("cl.exe", "cl")

    return is_win32, is_msvc


def host_has_strict_test_tools() -> bool:
    has_ps = bool(shutil.which("pwsh") or shutil.which("powershell"))
    if os.name == "nt":
        has_bash = Path("C:/msys64/usr/bin/bash.exe").is_file() or bool(
            shutil.which("bash")
        )
    else:
        has_bash = bool(shutil.which("bash"))
    return has_ps and has_bash


class TestCMakeTestInventory(unittest.TestCase):
    def test_validation_runs_after_all_registrations_and_targets(self) -> None:
        cm = (REPO_ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        lines = cm.splitlines()

        inv_strict_idx = next(
            (i for i, l in enumerate(lines) if "get_property(_cw_registered_tests " in l),
            None,
        )
        inv_all_idx = next(
            (i for i, l in enumerate(lines) if "get_property(_cw_registered_tests_all " in l),
            None,
        )
        bg_idx = next(
            (i for i, l in enumerate(lines) if "PROPERTY BUILDSYSTEM_TARGETS" in l),
            None,
        )
        self.assertIsNotNone(inv_strict_idx, "strict inventory snapshot not found in CMakeLists.txt")
        self.assertIsNotNone(inv_all_idx, "unconditional inventory snapshot not found in CMakeLists.txt")
        self.assertIsNotNone(bg_idx, "build-graph target sweep not found in CMakeLists.txt")

        last_add_test = max(
            i for i, l in enumerate(lines) if re.match(r"^\s*add_test\s*\(", l)
        )
        last_add_exe = max(
            i for i, l in enumerate(lines) if re.match(r"^\s*add_executable\s*\(", l)
        )
        self.assertGreater(
            inv_strict_idx,
            last_add_test,
            f"strict inventory snapshot (L{inv_strict_idx + 1}) precedes late add_test (L{last_add_test + 1})",
        )
        self.assertGreater(
            inv_all_idx,
            last_add_test,
            f"unconditional inventory snapshot (L{inv_all_idx + 1}) precedes late add_test (L{last_add_test + 1})",
        )
        self.assertGreater(
            bg_idx,
            last_add_exe,
            f"build-graph target sweep (L{bg_idx + 1}) precedes late add_executable (L{last_add_exe + 1})",
        )
        self.assertIn("cmake/expected_test_inventory.cmake", cm)
        self.assertIn("cw_verify_expected_test_inventory", cm)
        self.assertIn("cmake/read_release_meta.cmake", cm)

    def test_expected_inventory_verifier_helper_configs(self) -> None:
        """Unit-test cw_build_expected_test_inventory and
        cw_verify_expected_test_inventory helper logic across supported
        configurations (both strict CAVEWII_REQUIRE_TEST_TOOLS=ON combinations
        with Python+Bash+PowerShell and optional-tool BUILD_TESTING=ON
        combinations such as Linux without PowerShell, MSVC without Bash, and
        C-only). Real CMake registration drift is verified separately by
        test_actual_registered_inventory_matches_expected_manifest and
        test_disposable_cmake_configure_fails_when_late_route_omitted."""
        cmake_bin = find_cmake()
        inv_file = REPO_ROOT / "cmake" / "expected_test_inventory.cmake"
        self.assertTrue(inv_file.is_file(), "cmake/expected_test_inventory.cmake missing")

        configs = [
            # Strict full-tool Windows verify (CAVEWII_REQUIRE_TEST_TOOLS=ON)
            dict(
                name="win_verify_strict",
                Python3_Interpreter_FOUND="ON",
                BASH_EXECUTABLE="/usr/bin/bash",
                POWERSHELL_EXECUTABLE="powershell.exe",
                MSVC="OFF",
                WIN32="ON",
                _cw_audio_sdk_headers="ON",
                late_required=[
                    "test_c1split_refusal_6",
                    "test_c1retry_blocked_6",
                    "test_mem1_holes",
                    "test_mem1_holes_tools",
                    "test_cmake_test_inventory",
                    "test_mp_container_wire",
                ],
            ),
            # Strict full-tool Linux verify (CAVEWII_REQUIRE_TEST_TOOLS=ON, pwsh installed)
            dict(
                name="linux_verify_strict",
                Python3_Interpreter_FOUND="ON",
                BASH_EXECUTABLE="/bin/bash",
                POWERSHELL_EXECUTABLE="/usr/bin/pwsh",
                MSVC="OFF",
                WIN32="OFF",
                _cw_audio_sdk_headers="OFF",
                late_required=[
                    "test_c1split_refusal_6",
                    "test_c1retry_blocked_6",
                    "test_mem1_holes",
                    "test_mem1_holes_tools",
                    "test_cmake_test_inventory",
                    "test_mp_container_wire",
                ],
            ),
            # Linux CI without PowerShell (BUILD_TESTING=ON, CAVEWII_REQUIRE_TEST_TOOLS=OFF)
            dict(
                name="linux_no_powershell",
                Python3_Interpreter_FOUND="ON",
                BASH_EXECUTABLE="/bin/bash",
                POWERSHELL_EXECUTABLE="",
                MSVC="OFF",
                WIN32="OFF",
                _cw_audio_sdk_headers="OFF",
                late_required=[
                    "test_c1split_refusal_6",
                    "test_c1retry_blocked_6",
                    "test_mem1_holes",
                    "test_mem1_holes_tools",
                    "test_cmake_test_inventory",
                    "test_mp_container_wire",
                ],
            ),
            # Minimal C-only config (BUILD_TESTING=ON, CAVEWII_REQUIRE_TEST_TOOLS=OFF)
            dict(
                name="c_only",
                Python3_Interpreter_FOUND="OFF",
                BASH_EXECUTABLE="",
                POWERSHELL_EXECUTABLE="",
                MSVC="OFF",
                WIN32="OFF",
                _cw_audio_sdk_headers="OFF",
                late_required=[
                    "test_c1split_refusal_6",
                    "test_c1retry_blocked_6",
                    "test_mem1_holes",
                    "test_mp_container_wire",
                ],
            ),
            # MSVC + Windows + Python + PowerShell without Bash (CAVEWII_REQUIRE_TEST_TOOLS=OFF)
            dict(
                name="win_msvc_no_bash",
                Python3_Interpreter_FOUND="ON",
                BASH_EXECUTABLE="",
                POWERSHELL_EXECUTABLE="powershell.exe",
                MSVC="ON",
                WIN32="ON",
                _cw_audio_sdk_headers="OFF",
                late_required=[
                    "test_c1split_refusal_6",
                    "test_c1retry_blocked_6",
                    "test_mem1_holes",
                    "test_mem1_holes_tools",
                    "test_cmake_test_inventory",
                    "test_mp_container_wire",
                ],
            ),
        ]

        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            inv_cmake_path = str(inv_file).replace("\\", "/")
            for cfg in configs:
                cfg_header = (
                    "cmake_minimum_required(VERSION 3.14)\n"
                    f'set(Python3_Interpreter_FOUND {cfg["Python3_Interpreter_FOUND"]})\n'
                    f'set(BASH_EXECUTABLE "{cfg["BASH_EXECUTABLE"]}")\n'
                    f'set(POWERSHELL_EXECUTABLE "{cfg["POWERSHELL_EXECUTABLE"]}")\n'
                    f'set(MSVC {cfg["MSVC"]})\n'
                    f'set(WIN32 {cfg["WIN32"]})\n'
                    f'set(_cw_audio_sdk_headers {cfg["_cw_audio_sdk_headers"]})\n'
                    f'include("{inv_cmake_path}")\n'
                )
                script = tdp / f"check_{cfg['name']}.cmake"
                late_checks = "\n".join(
                    f'if(NOT "{t}" IN_LIST _exp)\n'
                    f'  message(FATAL_ERROR "late test {t} missing in {cfg["name"]}")\n'
                    f"endif()"
                    for t in cfg["late_required"]
                )
                script.write_text(
                    cfg_header
                    + "cw_build_expected_test_inventory(_exp)\n"
                    "set(_dedup ${_exp})\n"
                    "list(REMOVE_DUPLICATES _dedup)\n"
                    "list(LENGTH _exp _n1)\n"
                    "list(LENGTH _dedup _n2)\n"
                    'if(NOT _n1 EQUAL _n2)\n  message(FATAL_ERROR "duplicate names in expected inventory")\nendif()\n'
                    f"{late_checks}\n"
                    'cw_verify_expected_test_inventory("${_exp}")\n',
                    encoding="utf-8",
                    newline="\n",
                )
                r = subprocess.run(
                    [cmake_bin, "-P", str(script)],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(r.returncode, 0, msg=f"{cfg['name']} failed: {r.stderr}")

                # Negative check 1: dropping a late route must fail closed.
                neg = tdp / f"neg_{cfg['name']}.cmake"
                neg.write_text(
                    cfg_header
                    + "cw_build_expected_test_inventory(_exp)\n"
                    "list(REMOVE_ITEM _exp test_c1split_refusal_6)\n"
                    'cw_verify_expected_test_inventory("${_exp}")\n',
                    encoding="utf-8",
                    newline="\n",
                )
                rn = subprocess.run(
                    [cmake_bin, "-P", str(neg)],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertNotEqual(rn.returncode, 0, msg=f"{cfg['name']} neg must fail")
                self.assertIn("test_c1split_refusal_6", rn.stderr)

                # Negative check 2: an unexpected extra registration must fail closed.
                extra = tdp / f"extra_{cfg['name']}.cmake"
                extra.write_text(
                    cfg_header
                    + "cw_build_expected_test_inventory(_exp)\n"
                    "list(APPEND _exp test_unexpected_phantom_route)\n"
                    'cw_verify_expected_test_inventory("${_exp}")\n',
                    encoding="utf-8",
                    newline="\n",
                )
                re_res = subprocess.run(
                    [cmake_bin, "-P", str(extra)],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertNotEqual(re_res.returncode, 0, msg=f"{cfg['name']} extra must fail")
                self.assertIn("test_unexpected_phantom_route", re_res.stderr)

    def test_actual_registered_inventory_matches_expected_manifest(self) -> None:
        """Compare ACTUAL CMake-registered test names from the host's real
        build directory (CTestTestfile.cmake + CMakeCache.txt) against
        cw_build_expected_test_inventory, catching real drift between
        CMakeLists.txt and cmake/expected_test_inventory.cmake."""
        cmake_bin = find_cmake()
        inv_file = REPO_ROOT / "cmake" / "expected_test_inventory.cmake"

        host_is_win = os.name == "nt"
        candidate_dirs: list[Path] = []
        if os.environ.get("CW_TEST_BINARY_DIR"):
            candidate_dirs.append(Path(os.environ["CW_TEST_BINARY_DIR"]))
        else:
            for d in ("build-verify", "build-focus"):
                candidate_dirs.append(REPO_ROOT / d)

        chosen_dir: Path | None = None
        for d in candidate_dirs:
            ctest_file = d / "CTestTestfile.cmake"
            cache_file = d / "CMakeCache.txt"
            if not (ctest_file.is_file() and cache_file.is_file()):
                continue
            cache = parse_cmake_cache(cache_file)
            cache_is_win, _ = detect_build_platform(d, cache)
            # Do not compare a Windows build dir while running under Linux WSL (or vice versa).
            if cache_is_win != host_is_win:
                continue
            chosen_dir = d
            break

        if chosen_dir is None:
            # Standalone invocation on a host without an existing matching build
            # tree (e.g., fresh Linux WSL check): run a real disposable configure
            # of the unmutated repo CMakeLists.txt so we compare real CMake
            # registrations on this host.
            tdp = Path(tempfile.mkdtemp(prefix="cw_inv_real_"))
            try:
                bld = tdp / "bld"
                env = os.environ.copy()
                if os.name == "nt" and Path("C:/msys64/ucrt64/bin").is_dir():
                    env["PATH"] = "C:\\msys64\\ucrt64\\bin;" + env.get("PATH", "")
                req_tools = "ON" if host_has_strict_test_tools() else "OFF"
                r_cfg = subprocess.run(
                    [
                        cmake_bin,
                        "-S",
                        str(REPO_ROOT),
                        "-B",
                        str(bld),
                        "-G",
                        "Ninja",
                        "-DBUILD_TESTING=ON",
                        f"-DCAVEWII_REQUIRE_TEST_TOOLS={req_tools}",
                    ],
                    capture_output=True,
                    text=True,
                    env=env,
                    timeout=240,
                    check=False,
                )
                self.assertEqual(
                    r_cfg.returncode,
                    0,
                    msg=f"Real host CMake configure failed:\n{r_cfg.stdout[-1200:]}\n{r_cfg.stderr[-1200:]}",
                )
                self._verify_build_dir_against_manifest(cmake_bin, inv_file, bld)
            finally:
                shutil.rmtree(tdp, ignore_errors=True)
        else:
            self._verify_build_dir_against_manifest(cmake_bin, inv_file, chosen_dir)

    def _verify_build_dir_against_manifest(
        self, cmake_bin: str, inv_file: Path, build_dir: Path
    ) -> None:
        ctest_file = build_dir / "CTestTestfile.cmake"
        cache_file = build_dir / "CMakeCache.txt"
        actual_tests = parse_registered_tests(ctest_file)
        self.assertGreater(
            len(actual_tests),
            1800,
            f"Unexpectedly small registered test set in {ctest_file}: {len(actual_tests)}",
        )
        for required_late in (
            "test_c1split_refusal_6",
            "test_c1retry_blocked_6",
            "test_mem1_holes",
            "test_mp_container_wire",
        ):
            self.assertIn(required_late, actual_tests, f"{required_late} missing from {ctest_file}")

        cache = parse_cmake_cache(cache_file)
        py_found = "ON" if cache_found(cache, "_Python3_EXECUTABLE", "Python3_EXECUTABLE") else "OFF"
        bash_exe = cache_found(cache, "BASH_EXECUTABLE").replace("\\", "/")
        ps_exe = cache_found(cache, "POWERSHELL_EXECUTABLE").replace("\\", "/")
        cache_is_win, cache_is_msvc = detect_build_platform(build_dir, cache)
        is_win32 = "ON" if cache_is_win else "OFF"
        is_msvc = "ON" if cache_is_msvc else "OFF"
        audio_sdk = "ON" if cache_found(cache, "_cw_audio_sdk_headers") else "OFF"

        with tempfile.TemporaryDirectory() as td:
            scr = Path(td) / "verify_actual.cmake"
            inv_cmake_path = str(inv_file).replace("\\", "/")
            actual_cmake_list = ";".join(actual_tests)
            scr.write_text(
                "cmake_minimum_required(VERSION 3.14)\n"
                f"set(Python3_Interpreter_FOUND {py_found})\n"
                f'set(BASH_EXECUTABLE "{bash_exe}")\n'
                f'set(POWERSHELL_EXECUTABLE "{ps_exe}")\n'
                f"set(MSVC {is_msvc})\n"
                f"set(WIN32 {is_win32})\n"
                f"set(_cw_audio_sdk_headers {audio_sdk})\n"
                f'include("{inv_cmake_path}")\n'
                f'set(_actual "{actual_cmake_list}")\n'
                'cw_verify_expected_test_inventory("${_actual}")\n',
                encoding="utf-8",
                newline="\n",
            )
            r = subprocess.run(
                [cmake_bin, "-P", str(scr)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(
                r.returncode,
                0,
                msg=(
                    f"Actual CTest registrations in {build_dir} ({len(actual_tests)} tests; "
                    f"py={py_found} bash={bool(bash_exe)} ps={bool(ps_exe)} "
                    f"win32={is_win32} msvc={is_msvc} audio={audio_sdk}) "
                    f"do not match expected manifest:\n{r.stderr}"
                ),
            )

    def test_detect_platform_and_multiconfig_ctest_parser(self) -> None:
        """Verify MSVC compiler detection from CMakeCCompiler.cmake (not
        CMakeCache.txt) and indented multi-config CTestTestfile.cmake parsing."""
        with tempfile.TemporaryDirectory() as td:
            bld = Path(td)
            cmf = bld / "CMakeFiles" / "3.28.3"
            cmf.mkdir(parents=True)
            (cmf / "CMakeCCompiler.cmake").write_text(
                'set(CMAKE_C_COMPILER_ID "MSVC")\nset(MSVC 1)\n',
                encoding="utf-8",
            )
            (cmf / "CMakeSystem.cmake").write_text(
                'set(CMAKE_SYSTEM_NAME "Windows")\n',
                encoding="utf-8",
            )
            is_win32, is_msvc = detect_build_platform(bld, {})
            self.assertTrue(is_win32)
            self.assertTrue(is_msvc)

            ctest = bld / "CTestTestfile.cmake"
            ctest.write_text(
                'if(CTEST_CONFIGURATION_TYPE MATCHES "^([Dd][Ee][Bb][Uu][Gg])$")\n'
                '  add_test(test_alpha "Debug/test_alpha.exe")\n'
                '  add_test(test_beta "Debug/test_beta.exe")\n'
                'elseif(CTEST_CONFIGURATION_TYPE MATCHES "^([Rr][Ee][Ll][Ee][Aa][Ss][Ee])$")\n'
                '  add_test(test_alpha "Release/test_alpha.exe")\n'
                '  add_test(test_beta "Release/test_beta.exe")\n'
                "endif()\n",
                encoding="utf-8",
            )
            self.assertEqual(parse_registered_tests(ctest), ["test_alpha", "test_beta"])

    def test_disposable_cmake_configure_fails_when_late_route_omitted(self) -> None:
        """Omit late route test_c1split_refusal_6 in a disposable CMake tree and
        require real CMake configure to fail closed on inventory mismatch."""
        cmake_bin = find_cmake()
        orig_cm = (REPO_ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        target_line = "foreach(_c1split_route RANGE 0 6)"
        self.assertIn(target_line, orig_cm)
        mutated_cm = orig_cm.replace(target_line, "foreach(_c1split_route RANGE 0 5)", 1)
        self.assertNotEqual(orig_cm, mutated_cm)

        tdp = Path(tempfile.mkdtemp(prefix="cw_inv_fixture_"))
        linked: list[Path] = []
        try:
            src_dir = tdp / "src"
            bld_dir = tdp / "bld"
            src_dir.mkdir()
            for sub in ("source", "tests", "cmake", "tools", "third_party", "assets", "packs", "scripts"):
                s = REPO_ROOT / sub
                if s.is_dir():
                    dst = src_dir / sub
                    link_dir(s, dst)
                    linked.append(dst)
            for fname in ("VERSION", "RELEASE_SEQ"):
                shutil.copy2(REPO_ROOT / fname, src_dir / fname)
            (src_dir / "CMakeLists.txt").write_text(mutated_cm, encoding="utf-8", newline="\n")

            env = os.environ.copy()
            if os.name == "nt" and Path("C:/msys64/ucrt64/bin").is_dir():
                env["PATH"] = "C:\\msys64\\ucrt64\\bin;" + env.get("PATH", "")

            req_tools = "ON" if host_has_strict_test_tools() else "OFF"
            r = subprocess.run(
                [
                    cmake_bin,
                    "-S",
                    str(src_dir),
                    "-B",
                    str(bld_dir),
                    "-G",
                    "Ninja",
                    "-DBUILD_TESTING=ON",
                    f"-DCAVEWII_REQUIRE_TEST_TOOLS={req_tools}",
                ],
                capture_output=True,
                text=True,
                env=env,
                timeout=240,
                check=False,
            )
            self.assertNotEqual(
                r.returncode,
                0,
                msg="Omitting late route test_c1split_refusal_6 MUST fail CMake configure",
            )
            combined = r.stdout + "\n" + r.stderr
            self.assertIn(
                "CaveWii test inventory",
                combined,
                msg=f"Expected inventory mismatch error, got:\n{combined[-1500:]}",
            )
            self.assertIn(
                "test_c1split_refusal_6",
                combined,
                msg=f"Expected missing route name in error, got:\n{combined[-1500:]}",
            )
        finally:
            for d in linked:
                unlink_dir(d)
            shutil.rmtree(tdp, ignore_errors=True)


if __name__ == "__main__":
    unittest.main()
