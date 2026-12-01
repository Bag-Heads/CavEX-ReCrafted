"""Offline evidence for the fixed, pre-hardware soak leak policy."""
import json
from pathlib import Path
import random
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from leak_judge import LeakJudge


def heartbeat(second, free=16000, **fields):
    return dict(event="heartbeat", run_id="soak-test", up_ms=second * 1000,
                mem1_free_kb=free, mem2_free_kb=free, heap_free_kb=free,
                heap_arena_kb=30000, arena2_lo=0x90000000,
                heap_largest_kb=2048, mem2_carve_free_kb=4096,
                mem2_carve_largest_allocatable_bytes=2*1024*1024,
                mem2_carve_largest_valid=True, **fields)


def probe_for(event):
    return dict(event="heap_probe", run_id=event["run_id"], up_ms=event["up_ms"],
                build_id=event.get("build_id", "soak-build"),
                profile=event.get("profile", "perf_stress_5m"), valid=True,
                heap_arena_kb=event.get("heap_arena_kb", 30000),
                uord_kb=1000, ford_kb=event["heap_free_kb"], keep_kb=100,
                arena1_kb=event["mem1_free_kb"], arena2_lo=event.get("arena2_lo", 0x90000000),
                heap_largest_kb=event.get("heap_largest_kb", 2048), probe_us=10,
                mem2_refusals=0)


def census_for(event, count=0):
    return dict(event="mem2_census", run_id=event["run_id"], up_ms=event["up_ms"],
                build_id=event.get("build_id", "soak-build"),
                profile=event.get("profile", "perf_stress_5m"), mem2_refusals=count)


def note(judge, event):
    if type(event.get("up_ms")) is int and event["up_ms"] % 60000 == 0:
        judge.note(probe_for(event))
    judge.note(event)
    judge.note(census_for(event))


def series(duration=600, value=lambda t: 16000, offset=0):
    judge = LeakJudge(duration)
    for second in range(duration + 1):
        note(judge, heartbeat(second + offset, value(second)))
    return judge


class LeakJudgeTests(unittest.TestCase):
    def test_flat_pass(self):
        judge = series()
        self.assertIsNone(judge.complete_error())
        self.assertEqual(judge.report()["status"], "PASS")
        self.assertEqual(judge.report()["pools"]["mem1_free_kb"]["min_free_kb"], 16000)

    def test_steady_leak_fails_each_pool(self):
        for pool in ("mem1_free_kb", "mem2_free_kb", "heap_free_kb"):
            judge = LeakJudge(600)
            for second in range(601):
                event = heartbeat(second)
                event[pool] -= second // 3  # 20 KiB/min, within end-drop limit.
                note(judge, event)
            report = judge.report()
            self.assertEqual(report["status"], "FAIL", pool)
            self.assertLess(report["pools"][pool]["slope_kb_per_minute"], -8)

    def test_noisy_flat_pass(self):
        rng = random.Random(173)
        self.assertEqual(series(1800, lambda t: 16000 + rng.randint(-30, 30)).report()["status"], "PASS")

    def test_sawtooth_alloc_free_pass(self):
        self.assertEqual(series(1800, lambda t: 16000 - 4 * (t % 60)).report()["status"], "PASS")

    def test_late_persistent_step_drop_fails_independently(self):
        report = series(1800, lambda t: 16000 if t < 1560 else 15000).report()
        self.assertEqual(report["status"], "FAIL")
        self.assertEqual(report["pools"]["heap_free_kb"]["slope_kb_per_minute"], 0)
        self.assertGreater(report["pools"]["heap_free_kb"]["end_drop_kb"], 512)

    def test_warmup_allocation_is_excluded_from_slope(self):
        self.assertEqual(series(600, lambda t: 20000 - min(t, 180) * 10).report()["status"], "PASS")

    def test_true_free_replaces_arena_and_holes_leak_gates(self):
        judge = LeakJudge(600)
        for second in range(601):
            event = heartbeat(second)
            event["mem1_free_kb"] -= second // 3
            event["heap_free_kb"] += second // 3
            note(judge, event)
        self.assertEqual(judge.report()["pools"]["true_free_kb"]["slope_kb_per_minute"], 0)
        self.assertIn("fordblks", judge.complete_error())

    def test_fixed_threshold_boundaries(self):
        def gate(changes):
            judge = LeakJudge(600)
            for second in range(601):
                event = heartbeat(second)
                event.update(changes(second))
                note(judge, event)
            return judge.report()
        for arena, holes, largest, expected in [(1500, 1572, 1024, "PASS"),
                (1499, 1573, 1024, "FAIL"), (1500, 1571, 1024, "FAIL"),
                (1023, 5000, 1023, "FAIL")]:
            report = gate(lambda t: dict(mem1_free_kb=arena, heap_free_kb=holes, heap_largest_kb=largest))
            self.assertEqual(report["status"], expected, report)
        self.assertIn("largest free block", ";".join(gate(lambda t: dict(mem1_free_kb=1023, heap_largest_kb=1023))["errors"]))
        self.assertIn("MEM2 spill", ";".join(gate(lambda t: dict(arena2_lo=0x90000000 - (t > 300)))["errors"]))
        self.assertIn("MEM2 spill", ";".join(gate(lambda t: dict(arena2_lo=0x90000000 + (t > 300)))["errors"]))
        self.assertEqual(gate(lambda t: dict(heap_free_kb=16000 + 8 * (t // 60)))["status"], "PASS")
        self.assertIn("fordblks", ";".join(gate(lambda t: dict(heap_free_kb=16000 + 9 * (t // 60)))["errors"]))
        self.assertEqual(gate(lambda t: dict(mem1_free_kb=16000 - 8 * (t // 60)))["status"], "PASS")
        self.assertIn("true_free_kb: leak slope", ";".join(gate(lambda t: dict(mem1_free_kb=16000 - 9 * (t // 60)))["errors"]))

    def test_postwarmup_end_drop_uses_first_and_last_three_minutes(self):
        for drop, expected in [(512, "PASS"), (513, "FAIL")]:
            judge = LeakJudge(1800)
            for second in range(1801):
                event = heartbeat(second)
                event["mem1_free_kb"] -= drop if second >= 1560 else 0
                note(judge, event)
            self.assertEqual(judge.report()["status"], expected)
            self.assertEqual(judge.report()["pools"]["true_free_kb"]["end_drop_kb"], drop)

    def test_fragmentation_missing_invalid_and_stale_fail_closed(self):
        from leak_judge import FRAGMENTATION_FIELDS
        for key in FRAGMENTATION_FIELDS:
            for invalid in (None, -1, True, "0", 2**32):
                judge = series()
                event = probe_for(heartbeat(601))
                event[key] = invalid
                judge.note(event)
                self.assertFalse(judge.report()["fragmentation"]["measured"])
                self.assertIn("fragmentation not measured", judge.complete_error())
        judge = series()
        judge.note(dict(probe_for(heartbeat(601)), valid=False))
        self.assertIn("fragmentation not measured", judge.complete_error())

    def test_probe_gap_boundary_and_missing_tail(self):
        for gap, expected in ((150, "PASS"), (151, "FAIL")):
            judge = LeakJudge(900)
            for t in range(901):
                judge.note(heartbeat(t))
                if t <= 300 and t % 60 == 0 or t > 300 and (t-300) % gap == 0:
                    judge.note(probe_for(heartbeat(t)))
            judge.note(census_for(heartbeat(900)))
            self.assertEqual(judge.report()["status"], expected, judge.report())
        judge = LeakJudge(900)
        for t in range(901):
            judge.note(heartbeat(t))
            if t <= 720 and t % 60 == 0: judge.note(probe_for(heartbeat(t)))
        self.assertIn("gap exceeds 150", judge.complete_error())

    def test_old_build_without_probes_cannot_pass_fragmentation(self):
        judge = LeakJudge(600)
        for t in range(601): judge.note(heartbeat(t))
        self.assertIn("fragmentation not measured", judge.complete_error())
        self.assertEqual(judge.report()["fragmentation"]["status"], "FAIL")

    def test_mem2_exact_boundaries_missing_fields_and_refusal(self):
        for field, floor in (("mem2_carve_free_kb", 2048),
                             ("mem2_carve_largest_allocatable_bytes", 1048576)):
            for value in (floor, floor-1, None, True, -1, "2048"):
                judge = series()
                event = heartbeat(601); event[field] = value
                judge.note(event)
                judge.note(census_for(event))
                self.assertEqual(judge.report()["status"], "PASS" if value == floor else "FAIL")
        judge = series()
        judge.note(dict(probe_for(heartbeat(601)), mem2_refusals=1))
        self.assertIn("refusal", judge.complete_error())
        judge = series()
        judge.note(dict(heartbeat(601), mem2_carve_largest_valid=False))
        self.assertIn("not measured", judge.complete_error())

    def test_collector_stores_routes_and_identity_checks_heap_probe(self):
        import wii_telemetry_server as srv
        with tempfile.TemporaryDirectory() as directory:
            args = srv._selftest_args(Path(directory), "soak-test", "perf_stress_5m",
                                     soak_minutes=30, duration=1800)
            collector = srv.Collector(args)
            event = probe_for(heartbeat(0)) | {"build_id": args.expected_build}
            collector.process(event)
            stored = [json.loads(line) for line in collector.telemetry_path.read_text().splitlines()]
            self.assertIn(event, stored)
            self.assertEqual(collector.leak_judge.fragmentation_samples, 1)
            collector.process(event | {"build_id": "wrong-build"})
            self.assertEqual(collector.failure_class, "build_mismatch")
            self.assertEqual(collector.leak_judge.fragmentation_samples, 1)

    def test_collector_complete_probe_fixture_passes(self):
        import wii_telemetry_server as srv
        with tempfile.TemporaryDirectory() as directory:
            args = srv._selftest_args(Path(directory), "soak-test", "perf_stress_5m",
                                     soak_minutes=30, duration=1800)
            collector = srv.Collector(args)
            for t in range(1801): note(collector.leak_judge, heartbeat(t))
            collector.pass_("complete probe fixture")
            self.assertEqual(collector.pass_reason, "complete probe fixture")
            collector.write_result()
            result = json.loads((Path(directory) / "PASS.json").read_text())
            self.assertEqual(result["soak_leak"]["status"], "PASS")
            self.assertTrue(result["soak_leak"]["fragmentation"]["measured"])

    def test_final_census_missing_stale_invalid_and_late_refusal(self):
        judge = series()
        judge.census_ms = None
        self.assertIn("tail unmeasured", judge.complete_error())
        judge = series()
        judge.note(heartbeat(601))
        self.assertIn("tail unmeasured", judge.complete_error())
        judge.note(census_for(heartbeat(601), 1))
        self.assertIn("refusal recorded", judge.complete_error())
        for count in (None, True, -1, 2**32, "0"):
            judge = series()
            judge.note(census_for(heartbeat(600), count))
            self.assertIn("invalid final", judge.complete_error())

    def test_warmup_floors_and_spill_baseline_are_postwarmup(self):
        judge = LeakJudge(600)
        for t in range(601):
            event = heartbeat(t)
            if t < 300:
                event.update(mem1_free_kb=1, heap_free_kb=1, heap_largest_kb=1,
                             mem2_carve_free_kb=1, mem2_carve_largest_allocatable_bytes=1,
                             arena2_lo=0x90000000+t)
            note(judge, event)
        self.assertEqual(judge.report()["status"], "PASS", judge.report())
        self.assertEqual(judge.report()["fragmentation"]["max_probe_us"], 10)

    def test_collector_routes_census_and_rejects_wrong_identity(self):
        import wii_telemetry_server as srv
        with tempfile.TemporaryDirectory() as directory:
            args = srv._selftest_args(Path(directory), "soak-test", "perf_stress_5m",
                                     soak_minutes=30, duration=1800)
            collector = srv.Collector(args)
            event = census_for(heartbeat(1800), 1) | {"build_id": args.expected_build}
            collector.process(event)
            self.assertEqual(collector.leak_judge.mem2_refusals, 1)
            self.assertIn(event, [json.loads(x) for x in collector.telemetry_path.read_text().splitlines()])
            collector.process(event | {"build_id": "wrong-build"})
            self.assertEqual(collector.failure_class, "build_mismatch")

    def test_no_data_fails(self):
        self.assertEqual(LeakJudge(600).report()["status"], "FAIL")

    def test_missing_pool_anywhere_fails(self):
        judge = series()
        event = heartbeat(601)
        del event["mem2_free_kb"]
        note(judge, event)
        self.assertIn("mem2_free_kb", judge.complete_error())

    def test_invalid_pool_values_fail(self):
        for invalid in (-1, None, True, float("nan"), float("inf"), "16000"):
            judge = series()
            event = heartbeat(601)
            event["heap_free_kb"] = invalid
            note(judge, event)
            self.assertEqual(judge.report()["status"], "FAIL", repr(invalid))

    def test_missing_or_invalid_timestamp_fails(self):
        for invalid in (None, -1, True, "600000", 1.5):
            judge = series()
            event = heartbeat(601)
            event["up_ms"] = invalid
            note(judge, event)
            self.assertEqual(judge.report()["status"], "FAIL")

    def test_gap_reports_possible_hang(self):
        judge = LeakJudge(600)
        for second in range(601):
            if not 400 <= second <= 405:
                note(judge, heartbeat(second))
        report = judge.report()
        self.assertEqual(report["status"], "FAIL")
        self.assertEqual(report["gaps"][0]["gap_seconds"], 7)
        self.assertIn("possible hang", judge.complete_error())

    def test_missing_tail_fails(self):
        judge = LeakJudge(1800)
        for second in range(601):
            note(judge, heartbeat(second))
        self.assertIn("duration", judge.complete_error())

    def test_boot_epoch_offset_does_not_hide_short_run(self):
        judge = series(offset=12345)
        self.assertEqual(judge.report()["status"], "PASS")
        short = LeakJudge(1800)
        for second in range(601):
            note(short, heartbeat(second + 12345))
        self.assertEqual(short.report()["status"], "FAIL")

    def test_terminal_slack_is_at_most_two_seconds(self):
        for last, expected in ((598, "FAIL"), (599, "FAIL"), (600, "PASS")):
            # A 10-minute run also needs five complete post-warm-up minutes.
            judge = LeakJudge(600)
            for second in range(last + 1):
                note(judge, heartbeat(second))
            self.assertEqual(judge.report()["status"], expected)
        judge = LeakJudge(1800)
        for second in range(1799):
            note(judge, heartbeat(second))
        self.assertEqual(judge.report()["status"], "PASS")
        short = LeakJudge(1800)
        for second in range(1798):
            note(short, heartbeat(second))
        self.assertEqual(short.report()["status"], "FAIL")

    def test_time_reversal_and_uint32_reset_fail_closed(self):
        judge = series()
        note(judge, heartbeat(599))
        self.assertIn("reversal", judge.complete_error())
        judge = LeakJudge(600)
        note(judge, heartbeat(0) | {"up_ms": 2**32 - 1})
        note(judge, heartbeat(1))
        self.assertEqual(judge.report()["status"], "FAIL")

    def test_postwarmup_requires_five_complete_minutes(self):
        self.assertEqual(series(540).report()["status"], "FAIL")

    def test_nonheartbeat_events_are_ignored(self):
        judge = series()
        judge.note({"event": "profile_done"})
        self.assertEqual(judge.report()["status"], "PASS")

    def test_invalid_duration_is_refused(self):
        for invalid in (0, -1, True, float("nan"), float("inf"), "600"):
            with self.assertRaises(ValueError):
                LeakJudge(invalid)

    def test_one_minute_outlier_does_not_determine_robust_verdict(self):
        report = series(1800, lambda t: 14000 if 720 <= t < 780 else 16000).report()
        self.assertEqual(report["status"], "PASS")
        self.assertEqual(report["pools"]["mem2_free_kb"]["min_free_kb"], 14000)

    def test_growing_free_memory_passes(self):
        judge = LeakJudge(600)
        for second in range(601):
            event = heartbeat(second, 16000 + second)
            event["heap_free_kb"] = 16000
            note(judge, event)
        self.assertEqual(judge.report()["status"], "PASS")

    def test_missing_warmup_minute_cannot_pass(self):
        judge = LeakJudge(600)
        for second in range(601):
            if not 120 <= second < 180:
                note(judge, heartbeat(second))
        self.assertEqual(judge.report()["status"], "FAIL")

    def test_cli_isolates_run_and_missing_data_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "telemetry.ndjson"
            rows = [heartbeat(second) | {"build_id":"soak-build", "profile":"perf_stress_5m"} for second in range(601)]
            rows += [probe_for(row) for row in rows if row["up_ms"] % 60000 == 0]
            rows += [census_for(heartbeat(600))]
            rows.sort(key=lambda row: row["up_ms"])
            rows += [heartbeat(0) | {"run_id": "unrelated", "heap_free_kb": -1}]
            path.write_text("\n".join(map(json.dumps, rows)), encoding="utf-8")
            command = [sys.executable, str(ROOT / "tools/leak_judge.py"), str(path),
                       "--duration", "600", "--run-id", "soak-test", "--expected-build", "soak-build", "--profile", "perf_stress_5m"]
            result = subprocess.run(command, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(json.loads(result.stdout)["status"], "PASS")
            mixed = rows[:-1]
            mixed[350] = dict(mixed[350], build_id="other-build")
            path.write_text("\n".join(map(json.dumps, mixed)), encoding="utf-8")
            result = subprocess.run(command, capture_output=True, text=True)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn("identity", result.stdout)
            path.write_text('{"event":"heartbeat","run_id":"soak-test"}\n', encoding="utf-8")
            result = subprocess.run(command, capture_output=True, text=True)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertEqual(json.loads(result.stdout)["status"], "FAIL")


if __name__ == "__main__":
    unittest.main(verbosity=2)
