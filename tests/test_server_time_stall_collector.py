"""PERF-STALL: the collector FAILs server_time_stalled when the LOCAL server's
sim tick (heartbeat server_time) stops for SERVER_TIME_STALL_BEATS measured
beats. Only heartbeats carrying "paused": false are judged (R68): production
heartbeats before PERF-STALL part 2 have no pause indicator. Synthetic beats always run; recorded tapes (b41_ps stall, b39_ps PASS)
replay when the job's wii/ evidence directory is present."""
import importlib.util
from pathlib import Path
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
COLLECTOR = ROOT / 'tools/wii_telemetry_server.py'
spec = importlib.util.spec_from_file_location('stall_collector', COLLECTOR)
m = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = m
spec.loader.exec_module(m)
WII = ROOT.parent / 'wii'


def fresh():
    c = m.Collector.__new__(m.Collector)
    c.stall_prev, c.stall_armed, c.stall_run = None, False, 0
    c.stall_run_start, c.stall_max_run = None, 0
    return c


def beat(st, frame, **kw):
    b = {"world_loaded": True, "loading_screen": False, "mp_state": 0,
         "paused": False, "server_time": st, "frame_counter": frame, "tick": frame}
    b.update(kw)
    return b


def feed(c, beats):
    for b in beats:
        problem = c.note_server_time_stall(b)
        if problem:
            return problem
    return None


class StallGate(unittest.TestCase):
    N = m.SERVER_TIME_STALL_BEATS

    def test_limit_is_calibrated_value(self):
        self.assertEqual(self.N, 30)

    def test_stall_fails_at_limit_not_before(self):
        beats = [beat(10, 1), beat(30, 2)] + [beat(30, 3 + i) for i in range(self.N)]
        c = fresh()
        self.assertIsNone(feed(c, beats[:-1]))
        self.assertEqual(c.stall_run, self.N - 1)
        problem = c.note_server_time_stall(beats[-1])
        self.assertEqual(problem[1], "server_time_stalled")
        self.assertIn("stuck at 30 for %d" % self.N, problem[0])

    def test_advancing_time_never_fails(self):
        self.assertIsNone(feed(fresh(), [beat(20 * i, i) for i in range(500)]))

    def test_same_frame_resample_neither_counts_nor_resets(self):
        beats = [beat(0, 1), beat(5, 2)]
        for i in range(self.N - 1):
            beats += [beat(5, 3 + i), beat(5, 3 + i)]
        c = fresh()
        self.assertIsNone(feed(c, beats))
        self.assertEqual(c.stall_run, self.N - 1)

    def test_paused_loading_menu_and_online_end_the_chain(self):
        for kw in ({"paused": True}, {"loading_screen": True},
                   {"world_loaded": False}, {"mp_state": 4}):
            beats = [beat(0, 1), beat(5, 2)]
            beats += [beat(5, 3 + i, **kw) for i in range(3 * self.N)]
            beats += [beat(5, 1000 + i) for i in range(self.N - 1)]
            self.assertIsNone(feed(fresh(), beats), kw)

    def test_production_heartbeat_without_paused_and_30_beat_pause_never_fails(self):
        # R68: pre-part-2 production shape (no "paused" key); local play arms,
        # then a real pause menu freezes server_time for 3x the limit.
        beats = [beat(20 * i, i) for i in range(50)] + [
            beat(980, 50 + i) for i in range(3 * self.N)]
        for b in beats:
            del b["paused"]
        c = fresh()
        self.assertIsNone(feed(c, beats))
        self.assertEqual(c.stall_max_run, 0)

    def test_paused_field_must_be_a_real_false(self):
        for value in (None, 0, "false"):
            beats = [beat(0, 1), beat(5, 2)] + [beat(5, 3 + i) for i in range(2 * self.N)]
            for b in beats:
                b["paused"] = value
            self.assertIsNone(feed(fresh(), beats), value)

    def test_never_advanced_local_server_is_not_armed(self):
        # zp_mp3 shape: world loaded, mp_state 0, server_time 0 throughout.
        self.assertIsNone(feed(fresh(), [beat(0, i) for i in range(400)]))


def replay(name):
    out = subprocess.run([sys.executable, str(COLLECTOR), '--replay', str(WII / name)],
                         capture_output=True, text=True, timeout=600)
    return out.stdout + out.stderr


@unittest.skipUnless((WII / 'b41_ps/telemetry.ndjson').is_file(), 'recorded tapes unavailable')
class RecordedTapes(unittest.TestCase):
    def test_b41_ps_recorded_tape_is_not_graded_by_the_gate(self):
        # Recorded before the "paused" field: never judged; keeps its old class.
        text = replay('b41_ps')
        self.assertNotIn('server_time_stalled', text)
        self.assertIn('[replay] failure class: perf_server_budget_exceeded', text)

    def test_b41_ps_stall_trips_once_heartbeats_carry_paused_false(self):
        import json
        beats = []
        for line in (WII / 'b41_ps/telemetry.ndjson').open(encoding='utf-8', errors='replace'):
            if '"event":"heartbeat"' in line:
                b = json.loads(line)
                b["paused"] = False
                beats.append(b)
        problem = feed(fresh(), beats)
        self.assertEqual(problem[1], "server_time_stalled")
        self.assertIn("stuck at 709", problem[0])

    def test_b39_ps_still_passes(self):
        if not (WII / 'b39_ps/telemetry.ndjson').is_file():
            self.skipTest('b39_ps unavailable')
        self.assertIn('[replay] PASS', replay('b39_ps'))


if __name__ == '__main__':
    unittest.main()
