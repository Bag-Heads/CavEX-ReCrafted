#!/usr/bin/env python3
"""Recorded update_worst analyser checks; optional actual C formatter fixture."""
import copy
import importlib.util
import json
from pathlib import Path
import sys
import unittest
spec = importlib.util.spec_from_file_location("analyse_update_worst", Path(__file__).resolve().parents[1] / "tools/analyse_update_worst.py")
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)
fixture = None
if "--fixture" in sys.argv:
    i = sys.argv.index("--fixture")
    fixture = Path(sys.argv[i + 1])
    del sys.argv[i:i + 2]

def event():
    return dict(event="update_worst", v=1, run_id="fixture", build_id="pc", up_ms=1000,
        window_seq=1, window_us=1020000, updates=2, update_seq=1, elapsed_us=900000,
        deadline_us=50000, slack_us=0, overrun_us=850000, host_start_dim=0,
        host_end_dim=1, phase_start=7, phase_end=9, reason=1,
        exclusive_us=dict(zip(m.SPANS, [400,300,200,100,300,200,897900,300,200,100])),
        costs=[dict(n="save", slot=1, dim=1, c=2, sum_us=500, max_us=300)],
        window_costs=[dict(n="dispatch_ow", c=1, sum_us=40000, max_us=40000, p99_us=50000)])

class Analysis(unittest.TestCase):
    def test_partition_and_nested_costs(self):
        e = event()
        rows, costs, windows = m.analyse([dict(event="heartbeat"), e, e])
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["reason"], "portal")
        self.assertEqual(costs[0]["slot"], 1)
        self.assertEqual(windows[0]["p99_us"], 50000)
        # Nested work is retained as a separate table, not added to elapsed.
        self.assertEqual(rows[0]["elapsed_us"], 900000)
    def test_corrupt_partition_rejected(self):
        e = event(); e["exclusive_us"]["io_wait"] += 1
        with self.assertRaisesRegex(ValueError, "partition"):
            m.analyse([e])
    def test_slack_rejected(self):
        e = event(); e["slack_us"] = 1
        with self.assertRaisesRegex(ValueError, "slack"):
            m.analyse([e])
    def test_gap_and_wrap(self):
        e = event(); f = copy.deepcopy(e); f["window_seq"] = 4
        self.assertEqual(m.analyse([e,f])[0][1]["missing_windows"], 2)
        e["window_seq"] = 0xffffffff; f["window_seq"] = 0
        self.assertEqual(m.analyse([e,f])[0][1]["missing_windows"], 0)
    @unittest.skipUnless(fixture, "pass --fixture from CW_UPDATE_WORST_FIXTURE")
    def test_actual_c_formatter(self):
        rows, costs, windows = m.analyse(m.read_events([fixture]))
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["elapsed_us"], 900000)
        self.assertEqual(rows[0]["epilogue_us"], 897900)
        self.assertEqual(len(costs), 14)
        self.assertEqual(windows[0]["max_us"], 40000)

if __name__ == "__main__":
    unittest.main()
