"""Attribution is optional diagnostics; it cannot change the fixed leak policy."""
import importlib.util
from pathlib import Path
import sys
import unittest

module_path = (Path(sys.argv.pop(1)) if len(sys.argv) > 1
               else Path(__file__).resolve().parents[1] / "tools/leak_judge.py")
spec = importlib.util.spec_from_file_location("judge_under_test", module_path)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


class Attribution(unittest.TestCase):
    def run_series(self, attributed):
        judge = module.LeakJudge(660)
        for second in range(661):
            event = dict(event="heartbeat", up_ms=second * 1000,
                         mem1_free_kb=16000, mem2_free_kb=2000, heap_free_kb=1000,
                         mem2_carve_free_kb=4096,
                         mem2_carve_largest_allocatable_bytes=2 * 1024 * 1024,
                         mem2_carve_largest_valid=True)
            if attributed:
                event["m1k"] = [2 + second, 32, 0, 4, 4, 8]
            if second % 60 == 0:
                judge.note(dict(event="heap_probe", up_ms=second * 1000,
                                valid=True, heap_arena_kb=30000, uord_kb=1000,
                                ford_kb=1000, keep_kb=100, arena1_kb=16000,
                                arena2_lo=0x90000000, heap_largest_kb=2048,
                                probe_us=10, mem2_refusals=0))
            judge.note(event)
        judge.note(dict(event="mem2_census", up_ms=660000, mem2_refusals=0))
        return judge.report()

    def test_attribution_reports_growth_without_changing_verdict(self):
        old, new = self.run_series(False), self.run_series(True)
        self.assertEqual(old["status"], "PASS")
        for key in ("status", "errors", "policy", "pools"):
            self.assertEqual(old[key], new[key])
        owners = new["allocation_owners"]
        self.assertEqual(owners["m1_chunk_b"]["last_bytes"], 2048 + 660 * 1024)
        self.assertEqual(owners["m1_chunk_b"]["slope_kb_per_minute"], 60)
        self.assertEqual(owners["m1_region_b"]["slope_kb_per_minute"], 0)
        self.assertEqual(owners["m1_publication_b"]["peak_bytes"], 0)

    def test_legacy_and_invalid_attribution_explicitly_unavailable(self):
        report = self.run_series(False)
        self.assertEqual(report["allocation_owners"]["m1_chunk_b"]["samples"], 0)
        self.assertIsNone(report["allocation_owners"]["m1_chunk_b"]["last_bytes"])
        judge = module.LeakJudge(660)
        judge.note(dict(event="heartbeat", up_ms=0, mem1_free_kb=1,
                        mem2_free_kb=1, heap_free_kb=1, m1_chunk_b=True))
        self.assertEqual(judge.report()["allocation_owners"]["m1_chunk_b"]["samples"], 0)

    def test_bad_packed_values_are_bounded_and_ignored(self):
        for value in (True, "bad", None, -1, 4194305):
            judge = module.LeakJudge(660)
            judge.note(dict(event="heartbeat", up_ms=0, mem1_free_kb=1,
                            mem2_free_kb=1, heap_free_kb=1, m1k=[value] * 6))
            self.assertEqual(judge.report()["allocation_owners"]["m1_chunk_b"]["samples"], 0)


if __name__ == "__main__":
    unittest.main()
