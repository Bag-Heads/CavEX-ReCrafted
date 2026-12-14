"""Regression tests for the 2026-12-02 Wii test robot stress upgrades.

Proves both PASS and FAIL paths for:
  1. stress_health scorecard in PASS.json / FAIL.json / summary.md
     (MEM1 min, MEM1 largest free block from mem1_holes, MEM2 carve min,
     MEM2 largest contiguous free block, post-10s frame p95/p99 ignoring the
     first 10 s load burst, longest freeze, admit_diag refusals, connected ratio).
  2. Fail-fast setup_not_engaged abort on split_dims_6m (0 admit_diag / 0
     transfers) and world-bearing profiles (world never loaded).
  3. Opt-in stress threshold gates:
     - --min-mem2-largest-kb catches MEM2 fragmentation even when total free
       MEM2 looks healthy;
     - --min-mem1-free-kb catches low MEM1;
     - --max-freeze-ms catches long freezes;
     - --max-save-fails 0 turns save_fail_n > 0 into a hard FAIL;
     - --min-connected-ratio catches disconnected tails.
  4. PowerShell AST validation + -DryRun execution of tools/run_wii_master_stress.ps1
     plus AST validation of updated collect_staged_wii.ps1 / run_staged_wii_hardware.ps1.
"""
import importlib.util
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
_spec = importlib.util.spec_from_file_location(
    "wii_telemetry_server_stress_test", ROOT / "tools" / "wii_telemetry_server.py")
col = importlib.util.module_from_spec(_spec)
sys.modules[_spec.name] = col
_spec.loader.exec_module(col)


def _base_hb(run_id: str, profile: str, tick: int, **extra) -> dict:
    hb = {
        "event": "heartbeat",
        "run_id": run_id,
        "profile": profile,
        "build_id": "abc_12.02",
        "tick": tick,
        "up_ms": tick * 1000,
        "world_loaded": True,
        "fps": 60,
        "mem1_free_kb": 4200,
        "mem2_free_kb": 16000,
        "mem2_carve_free_kb": 10000,
        "mem2_carve_largest_valid": True,
        "mem2_carve_largest_allocatable_bytes": 6 * 1024 * 1024,
        "wd_hb_gap_max_ms": 180,
        "oom": 0,
        "mesh_trunc": 0,
        "save_fail_n": 0,
        "x": float(tick * 2),
        "z": 0.0,
        "fring": 2,
        "far_view_distance": 7,
    }
    hb.update(extra)
    return hb


def _split_dims_hb(run_id: str, tick: int, **extra) -> dict:
    hb = {
        "event": "heartbeat",
        "run_id": run_id,
        "profile": "split_dims_6m",
        "build_id": "abc_12.02",
        "tick": tick,
        "up_ms": tick * 1000,
        "guest": True,
        "gx": 0.5,
        "gy": 65.62,
        "gz": 0.5,
        "x": 0.5,
        "z": 0.5,
        "dim_v0": 0,
        "dim_v1": 0,
        "views_live": 2,
        "dims_active": False,
        "dims_phase": "seek",
        "srv_dim_host": 0,
        "srv_dim_guest": 0,
        "anchor_measuring": True,
        "world_loaded": True,
        "oom": 0,
        "tel_fail": 0,
        "tel_wto": 0,
        "tel_hb_repl": 0,
        "tel_drop": 0,
        "tel_abd": 0,
        "host_phase": "wait",
        "host_commits": 0,
        "slot1_cols": 0,
        "rel_sent": 0,
        "rel_rx": 0,
        "rel_slot": 0,
        "budget_valid": True,
        "budget_wii": True,
        "budget_phase": 2,
        "budget_resident": 120,
        "budget_live_backings": 120,
        "budget_reserved": 0,
        "budget_prepeak": 120,
        "budget_peak": 120,
        "budget_waits": 0,
        "transfer_request": 0,
        "guest_commits": 0,
        "transfer_actor": 255,
        "transfer_state": 0,
        "transfer_held": False,
        "transfer_source_draining": False,
        "transfer_restoring": False,
        "column_pool_used": 120,
        "column_pool_peak": 120,
        "column_pool_slabs": 4,
        "column_pool_overflow": 0,
        "column_pool_carve_fail": 0,
        "mem1_free_kb": 4200,
        "mem2_carve_free_kb": 4096,
        "wslot_v0": 0,
        "wslot_v1": 0,
    }
    hb.update(extra)
    return hb


def _finish_far_idle(c) -> None:
    col._selftest_census(c)
    c.process({
        "event": "profile_done",
        "run_id": c.args.run_id,
        "profile": c.args.profile,
        "build_id": c.args.expected_build,
        "status": "ok",
    })


def _make_collector(td: str, run_id: str, profile: str, **arg_overrides):
    args = col._selftest_args(
        Path(td) / run_id, run_id, profile,
        expected_build="abc_12.02", duration=0, **arg_overrides)
    return col.Collector(args)


class RobotStressUpgradeTests(unittest.TestCase):
    def test_stress_health_scorecard_and_post10s_warmup_exclusion(self):
        with tempfile.TemporaryDirectory() as td:
            c = _make_collector(td, "sh_ok", "far_idle_2m")
            # Emit a mem1_holes row with largest block = 2048 KB (top=2M, big=512K)
            c.process({
                "event": "mem1_holes",
                "run_id": "sh_ok",
                "profile": "far_idle_2m",
                "build_id": "abc_12.02",
                "valid": 1,
                "top": [0x81000000, 2048 * 1024],
                "big": [[0x80900000, 512 * 1024, 0, 0]],
                "shell": [2, 64, 10, 0],
            })
            # Emit 105 heartbeats (min_hb=100 for far_idle_2m): first 10 s have
            # terrible load-burst frame times (5 fps = 200 ms, perf_max_us =
            # 250000 us) that MUST NOT pollute post-10s steady frame p95/p99!
            # After 10 s, steady 60 fps (~16.67 ms) with one 33.33 ms spike at beat 50.
            frames = 0
            dur_us = 0
            for t in range(1, 106):
                if t <= 10:
                    frames += 5
                    dur_us += 1_000_000  # 200 ms/frame during load burst
                    pmax = 250_000
                elif t == 50:
                    frames += 30
                    dur_us += 1_000_000  # 33.33 ms/frame spike
                    pmax = 250_000       # unchanged cumulative max from boot
                else:
                    frames += 60
                    dur_us += 1_000_000  # 16.67 ms/frame steady
                    pmax = 250_000
                c.process(_base_hb(
                    "sh_ok", "far_idle_2m", t,
                    perf_frames=frames,
                    perf_duration_us=dur_us,
                    perf_max_us=pmax,
                    mem1_free_kb=3500 if t == 15 else 4200,
                    mem2_carve_free_kb=7500 if t == 18 else 10000,
                    mem2_carve_largest_allocatable_bytes=(
                        3072 * 1024 if t == 18 else 6144 * 1024),
                    wd_hb_gap_max_ms=420 if t >= 12 else 180,
                ))
            _finish_far_idle(c)
            rc = c.write_result()
            self.assertEqual(rc, 0)
            data = json.loads((Path(td) / "sh_ok" / "PASS.json").read_text(encoding="utf-8"))
            sh = data["stress_health"]
            self.assertEqual(sh["mem1_free_min_kb"], 3500)
            self.assertEqual(sh["mem1_largest_free_min_kb"], 2048)
            self.assertEqual(sh["mem2_carve_free_min_kb"], 7500)
            self.assertEqual(sh["mem2_carve_largest_min_kb"], 3072)
            self.assertEqual(sh["longest_freeze_ms"], 420.0)
            self.assertEqual(sh["longest_freeze_source"], "wd_hb_gap_max_ms")
            # Post-10s frame p95/p99 must reflect steady gameplay (<=34 ms),
            # NOT the 200 ms initial load burst!
            self.assertGreaterEqual(sh["post_load_samples"], 90)
            self.assertLess(sh["post_load_frame_p95_ms"], 20.0)
            self.assertAlmostEqual(sh["post_load_frame_p99_ms"], 33.33, places=1)
            self.assertEqual(sh["connected_ratio"], 1.0)
            self.assertEqual(sh["save_fail_max"], 0)
            self.assertEqual(sh["admit_refusal_count"], 0)
            summary_md = (Path(td) / "sh_ok" / "summary.md").read_text(encoding="utf-8")
            self.assertIn("Stress health:", summary_md)
            self.assertIn("MEM1 min=3500KB", summary_md)
            self.assertIn("largest=3072KB", summary_md)

    def test_fail_fast_split_dims_aborts_on_zero_activity(self):
        """Reproduces the Dec 2 370-beat / 0-admit_diag wasted run and proves it
        aborts early at 120 s as setup_not_engaged."""
        with tempfile.TemporaryDirectory() as td:
            c = _make_collector(
                td, "sd_dead", "split_dims_6m", fail_fast_engage_s=120)
            for t in range(1, 130):
                if c.done:
                    break
                c.process(_split_dims_hb("sd_dead", t))
            self.assertTrue(c.done)
            self.assertEqual(c.failure_class, "setup_not_engaged")
            self.assertLess(c.hb_count, 125)

    def test_fail_fast_split_dims_does_not_abort_when_admit_diag_arrives(self):
        with tempfile.TemporaryDirectory() as td:
            c = _make_collector(
                td, "sd_live", "split_dims_6m", fail_fast_engage_s=30)
            c.process({
                "event": "admit_diag",
                "run_id": "sd_live",
                "seq": 1,
                "up_ms": 15000,
                "op": "reserve",
                "actor": "host",
                "from_dim": 0,
                "to_dim": -1,
                "branch": "new",
                "result": "ok",
                "arena1_free_bytes": 1800 * 1024,
            })
            for t in range(1, 45):
                c.process(_split_dims_hb("sd_live", t))
            self.assertFalse(c.done, c.fail_reason)
            self.assertEqual(c.stress_health.admit_diag_count, 1)
            self.assertEqual(c.stress_health.admit_refusal_count, 0)
            self.assertEqual(c.stress_health.arena1_free_min_kb, 1800)

    def test_fail_fast_world_not_loaded_aborts_early(self):
        with tempfile.TemporaryDirectory() as td:
            c = _make_collector(
                td, "wl_dead", "far_walk_6m", fail_fast_engage_s=60)
            for t in range(1, 75):
                if c.done:
                    break
                c.process(_base_hb("wl_dead", "far_walk_6m", t, world_loaded=False))
            self.assertTrue(c.done)
            self.assertEqual(c.failure_class, "setup_not_engaged")
            self.assertLess(c.hb_count, 65)

    def test_mem2_fragmentation_gate_catches_small_largest_block_with_high_total_free(self):
        with tempfile.TemporaryDirectory() as td:
            c = _make_collector(
                td, "frag_fail", "far_idle_2m", min_mem2_largest_kb=2048)
            for t in range(1, 105):
                c.process(_base_hb(
                    "frag_fail", "far_idle_2m", t,
                    # Total free looks healthy (8 MB), but largest contiguous
                    # block collapsed to 1024 KB -> must FAIL!
                    mem2_carve_free_kb=8192,
                    mem2_carve_largest_valid=True,
                    mem2_carve_largest_allocatable_bytes=(
                        1024 * 1024 if t == 15 else 4096 * 1024),
                ))
            _finish_far_idle(c)
            self.assertEqual(c.failure_class, "stress_mem2_fragmented")
            self.assertIn("1024 KB", c.fail_reason)

    def test_mem1_freeze_savefail_and_connected_ratio_gates(self):
        # 1. MEM1 low
        with tempfile.TemporaryDirectory() as td:
            c = _make_collector(td, "m1_low", "far_idle_2m", min_mem1_free_kb=1024)
            for t in range(1, 105):
                c.process(_base_hb("m1_low", "far_idle_2m", t,
                                   mem1_free_kb=700 if t == 10 else 3000))
            _finish_far_idle(c)
            self.assertEqual(c.failure_class, "stress_mem1_low")

        # 2. Longest freeze exceeded
        with tempfile.TemporaryDirectory() as td:
            c = _make_collector(td, "frz_hi", "far_idle_2m", max_freeze_ms=2500)
            for t in range(1, 105):
                c.process(_base_hb("frz_hi", "far_idle_2m", t,
                                   wd_hb_gap_max_ms=2900 if t >= 12 else 200))
            _finish_far_idle(c)
            self.assertEqual(c.failure_class, "stress_freeze_exceeded")

        # 3. Zero save-failure gate
        with tempfile.TemporaryDirectory() as td:
            c = _make_collector(td, "sf_fail", "far_idle_2m", max_save_fails=0)
            for t in range(1, 105):
                c.process(_base_hb("sf_fail", "far_idle_2m", t,
                                   save_fail_n=1 if t >= 15 else 0))
            _finish_far_idle(c)
            self.assertEqual(c.failure_class, "stress_save_failed")

        # 4. Connected ratio gate
        with tempfile.TemporaryDirectory() as td:
            c = _make_collector(td, "conn_low", "far_idle_2m", min_connected_ratio=0.95)
            for t in range(1, 105):
                c.process(_base_hb("conn_low", "far_idle_2m", t,
                                   world_loaded=(t <= 90)))
            _finish_far_idle(c)
            self.assertEqual(c.failure_class, "stress_connected_ratio_low")

    def test_admit_diag_refusal_is_recorded_in_stress_health(self):
        with tempfile.TemporaryDirectory() as td:
            c = _make_collector(td, "adm_ref", "far_idle_2m")
            c.process({
                "event": "admit_diag",
                "run_id": "adm_ref",
                "seq": 7,
                "up_ms": 42000,
                "op": "reserve",
                "actor": "guest",
                "from_dim": 0,
                "to_dim": -1,
                "branch": "new",
                "result": "no_mem1",
                "arena1_free_bytes": 900 * 1024,
                "requested_bytes": 1200 * 1024,
                "charged_mem1_bytes": 1200 * 1024,
                "shell_pool": [2, 64, 12, 1],
            })
            for t in range(1, 105):
                c.process(_base_hb("adm_ref", "far_idle_2m", t))
            _finish_far_idle(c)
            c.write_result()
            data = json.loads((Path(td) / "adm_ref" / "PASS.json").read_text(encoding="utf-8"))
            sh = data["stress_health"]
            self.assertEqual(sh["admit_diag_count"], 1)
            self.assertEqual(sh["admit_refusal_count"], 1)
            self.assertEqual(sh["first_admit_refusal"]["result"], "no_mem1")
            self.assertEqual(sh["shell_fallback_max"], 1)

    def test_g9_worst_tick_is_captured_in_stress_health(self):
        with tempfile.TemporaryDirectory() as td:
            c = _make_collector(td, "wt_ok", "far_idle_2m")
            c.process({
                "event": "g9_worst_tick",
                "run_id": "wt_ok",
                "seq": 1,
                "tick": 120,
                "dim": 0,
                "flags": 1,
                "tick_us": 42000,
                "rt_us": 5000,
                "wt_us": 37000,
                "ckpt": [1, 18000],
            })
            c.process({
                "event": "g9_worst_tick",
                "run_id": "wt_ok",
                "seq": 2,
                "tick": 240,
                "dim": -1,
                "flags": 3,
                "tick_us": 78000,
                "rt_us": 6000,
                "wt_us": 72000,
                "ckpt": [1, 51000],
            })
            c.process({
                "event": "g9_worst_tick",
                "run_id": "wt_ok",
                "seq": 3,
                "tick": 360,
                "dim": 0,
                "flags": 57,
                "tick_us": 172000,
                "rt_us": 985,
                "wt_us": 2010,
                "ckpt": [0, 0],
            })
            for t in range(1, 105):
                c.process(_base_hb("wt_ok", "far_idle_2m", t))
            _finish_far_idle(c)
            rc = c.write_result()
            self.assertEqual(rc, 0)
            data = json.loads((Path(td) / "wt_ok" / "PASS.json").read_text(encoding="utf-8"))
            sh = data["stress_health"]
            self.assertEqual(sh["worst_tick_count"], 3)
            self.assertEqual(sh["worst_tick"]["tick_us"], 172000)
            self.assertEqual(sh["worst_tick"]["wt_us"], 2010)
            self.assertEqual(sh["worst_tick"]["seq"], 3)

    def test_master_stress_runner_powershell_syntax_and_dry_run(self):
        shell = shutil.which("pwsh") or shutil.which("powershell")
        if not shell:
            self.skipTest("PowerShell not available")
        for script_rel in (
            "tools/run_wii_master_stress.ps1",
            "tools/collect_staged_wii.ps1",
            "tools/run_staged_wii_hardware.ps1",
        ):
            p = str(ROOT / script_rel).replace("'", "''")
            ast_cmd = (
                "$t=$null;$e=$null;"
                f"[void][System.Management.Automation.Language.Parser]::ParseFile('{p}',[ref]$t,[ref]$e);"
                "if($e.Count){throw ($e[0].Message)}; 'OK'"
            )
            r = subprocess.run(
                [shell, "-NoProfile", "-NonInteractive", "-Command", ast_cmd],
                capture_output=True, text=True, check=False)
            self.assertEqual(r.returncode, 0, f"{script_rel} parse failed: {r.stderr}")

        # Dry-run all 5 suites cleanly without touching hardware
        dry = subprocess.run(
            [shell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
             str(ROOT / "tools" / "run_wii_master_stress.ps1"),
             "-WiiHost", "127.0.0.1", "-Suite", "all", "-EnableAsyncAutosave", "-DryRun"],
            capture_output=True, text=True, check=False)
        self.assertEqual(dry.returncode, 0, dry.stdout + dry.stderr)
        self.assertIn("[DRY-RUN] Plan validated cleanly.", dry.stdout)
        self.assertIn("split_dims_6m", dry.stdout)
        self.assertIn("lod.high_detail_radius=2", dry.stdout)
        self.assertIn("debug.split_dims_order=1", dry.stdout)
        self.assertIn("debug.split_dims_real_terrain=1", dry.stdout)
        self.assertIn("experimental.g9_save_io_int=1", dry.stdout)
        self.assertIn("far_walk_30m_soak", dry.stdout)


if __name__ == "__main__":
    unittest.main()
