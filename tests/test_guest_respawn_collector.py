"""GUEST-RESPAWN-PROFILE: the collector's split_guest_respawn_3m grading on
synthetic tapes (no hardware): a clean run (both measured respawns inside
30 s, Leave while LOADING, Join) PASSes with the seconds quoted; today's bug
(press 1 LOADING_FAILED at ~30 s, "Retry Respawn") FAILs
guest_respawn_stuck; a stuck press after the rejoin, a missed Leave window,
a respawn over the bound behind an "ok", a missing verdict row, a malformed
row, another run's row and a clock going backwards each FAIL by name; the
rows reach only this profile's evidence."""
import copy
import importlib.util
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
COLLECTOR = ROOT / 'tools/wii_telemetry_server.py'
spec = importlib.util.spec_from_file_location('gr_collector', COLLECTOR)
m = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = m
spec.loader.exec_module(m)

RUN = "gr_s12345"


def row(ms, step, deaths=0, presses=0, respawns=0, press=(-1, -1, -1),
        alive=(-1, -1, -1), loading=(-1, -1, -1), leave=-1, join=-1,
        srv_phase=0, timeouts=0, failure_serial=0, verdict=None):
    r = {"event": "guest_respawn", "v": 1, "ms": ms, "step": step,
         "deaths": deaths, "presses": presses, "respawns": respawns,
         "press_ms": list(press), "t_loading": list(loading),
         "t_client_ready": [-1, -1, -1], "t_ready_sent": [-1, -1, -1],
         "t_srv_alive": [-1, -1, -1], "t_alive": list(alive),
         "kill_ms": [-1, -1], "leave_ms": leave, "left_ms": -1,
         "join_ms": join, "lethal": 1, "host_ready": 1,
         "g": {"phase": 4, "session": 1, "ready": 1, "alive": 1, "ui": 0,
               "sel": 0, "commit": 0, "exit": [0, 0], "loading": 0,
               "ack_pending": 0, "awaiting_commit": 0,
               "failure_serial": failure_serial, "failure": 0, "rec": 0,
               "resumes": 0},
         "ring": [-1, -1, -1],
         "srv": {"actor": 1, "health": 20, "phase": srv_phase, "ready": 0,
                 "loading_ticks": 0, "col_sent": -1, "cap": 0,
                 "exits_dead": timeouts, "timeouts": timeouts},
         "shots": 0, "run_id": RUN}
    if verdict is not None:
        r["verdict"] = verdict
    return r


def clean_tape():
    rows = [row(0, "wait_ready"), row(30000, "settle1"),
            row(35000, "kill1"), row(35100, "death_ui1", 1),
            row(36400, "hold1", 1)]
    p = (36500, -1, -1)
    for t in range(37000, 41000, 1000):
        rows.append(row(t, "respawn1", 1, 1, 0, press=p,
                        loading=(200, -1, -1), srv_phase=2))
    a = (4200, -1, -1)
    rows += [row(41000, "settle2", 1, 1, 1, press=p, alive=a),
             row(46000, "kill2", 1, 1, 1, press=p, alive=a)]
    p = (36500, 47600, -1)
    rows += [row(47700, "loading2", 2, 2, 1, press=p, alive=a,
                 loading=(200, 210, -1), srv_phase=2),
             row(48300, "leave_hold", 2, 2, 1, press=p, alive=a),
             row(50000, "left", 2, 2, 1, press=p, alive=a, leave=2400),
             row(51000, "join", 2, 2, 1, press=p, alive=a, leave=2400)]
    p = (36500, 47600, 55000)
    for t in range(56000, 60000, 1000):
        rows.append(row(t, "respawn3", 3, 3, 1, press=p, alive=a,
                        leave=2400, join=2600, srv_phase=2))
    a = (4200, -1, 5100)
    rows.append(row(61000, "tail", 3, 3, 2, press=p, alive=a, leave=2400,
                    join=2600))
    rows.append(row(66000, "done", 3, 3, 2, press=p, alive=a, leave=2400,
                    join=2600, verdict="ok"))
    return rows


def stuck_tape():
    """Today's GUEST-RESPAWN-STUCK: press 1 LOADING; the server's LOADING
    bound answers LOADING_FAILED (Retry Respawn) at ~30 s."""
    rows = [row(0, "wait_ready"), row(30000, "settle1"),
            row(35000, "kill1"), row(35100, "death_ui1", 1),
            row(36400, "hold1", 1)]
    p = (36500, -1, -1)
    for t in range(37000, 66000, 1000):
        rows.append(row(t, "respawn1", 1, 1, 0, press=p,
                        loading=(200, -1, -1), srv_phase=2))
    rows.append(row(66600, "failed", 1, 1, 0, press=p, loading=(200, -1, -1),
                    timeouts=1, failure_serial=1, verdict="respawn1_failed"))
    return rows


def evidence(rows, done="ok"):
    e = m.GuestRespawnEvidence(RUN)
    for r in rows:
        e.note(r)
    if done is not None:
        e.note_profile_done(done)
    return e


class Grading(unittest.TestCase):
    def test_registry(self):
        p = m.PROFILES[m.GUEST_RESPAWN_PROFILE]
        self.assertEqual(p["scenario"], "guest_respawn")
        self.assertEqual(p["duration"], 210)
        self.assertNotIn(m.GUEST_RESPAWN_PROFILE, m.SPLIT_PROFILES)

    def test_clean_run_passes_and_quotes_seconds(self):
        e = evidence(clean_tape())
        self.assertIsNone(e.complete_error())
        s = e.summary()
        self.assertEqual(s["press_to_alive_s"], [4.2, None, 5.1])
        self.assertEqual(s["presses"], 3)
        self.assertEqual(s["respawns"], 2)
        self.assertEqual(s["leave_ms_after_press2"], 2400)

    def test_todays_bug_fails_stuck(self):
        problem = evidence(stuck_tape(), done="respawn1_failed").complete_error()
        self.assertEqual(problem[1], "guest_respawn_stuck")
        self.assertIn("respawn1_failed", problem[0])
        self.assertIn("timeouts 1", problem[0])

    def test_stuck_after_rejoin(self):
        rows = clean_tape()[:-2]
        f = copy.deepcopy(rows[-1])
        f.update(step="failed", ms=95000, verdict="respawn3_stuck")
        rows.append(f)
        problem = evidence(rows, done="respawn3_stuck").complete_error()
        self.assertEqual(problem[1], "guest_respawn_rejoin_stuck")

    def test_leave_window_missed(self):
        rows = clean_tape()[:7]
        f = copy.deepcopy(rows[-1])
        f.update(step="failed", ms=48000, verdict="leave_window_missed")
        rows.append(f)
        problem = evidence(rows, done="leave_window_missed").complete_error()
        self.assertEqual(problem[1], "guest_respawn_leave_join_failed")

    def test_over_bound_behind_ok_fails(self):
        rows = clean_tape()
        rows[-1]["t_alive"] = [31000, -1, 5100]
        problem = evidence(rows).complete_error()
        self.assertEqual(problem[1], "guest_respawn_stuck")
        self.assertIn("31000", problem[0])

    def test_incomplete_leave_join_behind_ok_fails(self):
        rows = clean_tape()
        rows[-1]["join_ms"] = -1
        self.assertEqual(evidence(rows).complete_error()[1],
                         "guest_respawn_leave_join_failed")

    def test_missing_final_row(self):
        problem = evidence(clean_tape()[:-1]).complete_error()
        self.assertEqual(problem[1], "guest_respawn_evidence_invalid")
        self.assertIn("no final", problem[0])

    def test_malformed_row(self):
        rows = clean_tape()
        del rows[3]["srv"]
        self.assertEqual(evidence(rows).complete_error()[1],
                         "guest_respawn_evidence_invalid")
        rows = clean_tape()
        rows[3]["t_alive"] = [1, 2]
        self.assertEqual(evidence(rows).complete_error()[1],
                         "guest_respawn_evidence_invalid")

    def test_other_run_and_backwards_clock(self):
        rows = clean_tape()
        rows[4]["run_id"] = "someone_else"
        self.assertIn("run_id", evidence(rows).complete_error()[0])
        rows = clean_tape()
        rows[6]["ms"] = 10
        self.assertIn("backwards", evidence(rows).complete_error()[0])

    def test_profile_done_not_ok(self):
        self.assertEqual(evidence(clean_tape(), done="x").complete_error()[1],
                         "guest_respawn_setup_failed")

    def test_no_profile_done_never_passes(self):
        """Astra r1 (97c7535a1): a clean tape with NO profile_done row (the
        duration-based completion path) must never PASS."""
        problem = evidence(clean_tape(), done=None).complete_error()
        self.assertIsNotNone(problem)
        self.assertEqual(problem[1], "guest_respawn_evidence_invalid")
        self.assertIn("profile_done", problem[0])

    def test_no_rows(self):
        self.assertEqual(evidence([]).complete_error()[1],
                         "guest_respawn_evidence_invalid")


if __name__ == "__main__":
    unittest.main()
