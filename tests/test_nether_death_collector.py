"""NETHER-DEATH-PROFILE: the collector's split_nether_death_3m grading on
synthetic tapes (no hardware): a clean two-death run PASSes with the ~1 s
guest gap quoted as the known SDF-GUEST-PAUSE; a frozen world clock (the SDF
signature) FAILs nether_death_world_frozen; a second death that never
respawns, a long guest refusal gap, a missing verdict row and a malformed row
each FAIL by name; other profiles ignore the rows."""
import importlib.util
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
COLLECTOR = ROOT / 'tools/wii_telemetry_server.py'
spec = importlib.util.spec_from_file_location('nd_collector', COLLECTOR)
m = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = m
spec.loader.exec_module(m)

RUN = "nd_s12345"


def row(ms, step, sim, deaths=0, respawns=0, gap_max=0, move_gap=0,
        stall=0, d2r=(-1, -1), verdict=None, digs=3, posts=3):
    r = {"event": "nether_death", "v": 1, "ms": ms, "step": step,
         "deaths": deaths, "respawns": respawns, "sim": sim,
         "dim": [-1, -1], "srv_dim": [-1, -1], "host_alive": True,
         "death_ui": False, "loading": False, "g_present": True,
         "g_pos_ok": ms // 50, "g_digs": digs, "g_dig_posts": posts,
         "g_dig_none": 0, "g_gap_ms": 0, "g_gap_max_ms": gap_max,
         "g_gap_max_step": "respawn1", "g_move_gap_max_ms": move_gap,
         "sim_stall_max_ms": stall, "d2r_ms": list(d2r),
         "kill_ms": [-1, -1], "lethal": 1, "run_id": RUN,
         "g_dig_refused": 0, "w_attempts": [10, 10], "w_none": [0, 0],
         "w_digs": [8, 8], "w_pos": [100, 100]}
    if verdict is not None:
        r["verdict"] = verdict
    return r


def clean_tape():
    rows = [row(0, "wait_nether", 100)]
    t, sim = 1000, 120
    for step in ("settle1",) * 4 + ("kill1", "death_ui1", "grace1", "hold1") \
            + ("respawn1",) * 3 + ("settle2",) * 6 \
            + ("kill2", "death_ui2", "grace2", "hold2") + ("respawn2",) * 3 \
            + ("tail",) * 10:
        deaths = 0 if step in ("settle1", "kill1") else (
            1 if step in ("death_ui1", "grace1", "hold1", "respawn1",
                          "settle2", "kill2") else 2)
        respawns = 0 if deaths == 0 or step in ("death_ui1", "grace1", "hold1",
                                                "respawn1") else (
            1 if step in ("settle2", "kill2", "death_ui2", "grace2", "hold2",
                          "respawn2") else 2)
        rows.append(row(t, step, sim, deaths, respawns, gap_max=1100))
        t += 1000
        sim += 20
    rows.append(row(t, "done", sim, 2, 2, gap_max=1100, d2r=(2400, 2100),
                    verdict="ok", digs=60, posts=62))
    return rows


def frozen_tape():
    rows = [row(0, "wait_nether", 100), row(1000, "settle1", 120),
            row(5000, "kill1", 200), row(6000, "death_ui1", 220, 1),
            row(7200, "hold1", 244, 1)]
    # the Respawn press: the switch latches, the clock stops for good
    for i in range(30):
        rows.append(row(8000 + 1000 * i, "respawn1", 260, 1,
                        gap_max=1000 * i))
    rows.append(row(38500, "failed", 260, 1, 0, gap_max=30500, stall=30500,
                    verdict="host_never_respawned"))
    return rows


def evidence(rows, done="ok"):
    e = m.NetherDeathEvidence(RUN)
    for r in rows:
        e.note(r)
    if done is not None:
        e.note_profile_done(done)
    return e


class Grading(unittest.TestCase):
    def test_registry(self):
        p = m.PROFILES[m.NETHER_DEATH_PROFILE]
        self.assertEqual(p["scenario"], "nether_death")
        self.assertEqual(p["duration"], 210)
        self.assertNotIn(m.NETHER_DEATH_PROFILE, m.SPLIT_PROFILES)

    def test_clean_run_passes_and_quotes_known_gap(self):
        e = evidence(clean_tape())
        self.assertIsNone(e.complete_error())
        s = e.summary()
        self.assertEqual(s["death_to_respawn_ms"], [2400, 2100])
        self.assertEqual(s["guest_dig_gap_max_ms"], 1100)
        self.assertIn("known SDF-GUEST-PAUSE", s["guest_dig_gap_label"])
        self.assertIn("not available", s["ckpt_span_source"])

    def test_ckpt_span_quoted_from_update_worst(self):
        e = m.NetherDeathEvidence(RUN)
        rows = clean_tape()
        for r in rows[:6]:
            e.note(r)
        e.note_update_worst({"event": "update_worst", "reason": 5,
                             "exclusive_us": {"checkpoint": 812345}})
        e.note_update_worst({"event": "update_worst", "reason": 2,
                             "exclusive_us": {"checkpoint": 1234}})
        for r in rows[6:]:
            e.note(r)
        self.assertIsNone(e.complete_error())
        self.assertEqual(e.summary()["ckpt_span_us_max"], 812345)
        self.assertEqual(e.summary()["ckpt_span_reason"], 5)

    def test_frozen_clock_fails(self):
        problem = evidence(frozen_tape(), done="host_never_respawned").complete_error()
        self.assertEqual(problem[1], "nether_death_world_frozen")
        self.assertIn("world clock frozen", problem[0])
        self.assertIn("host_never_respawned", problem[0])

    def test_frozen_clock_fails_even_if_device_says_ok(self):
        rows = clean_tape()
        for r in rows[8:20]:
            r["sim"] = 777  # rows say the clock stood still for 12 s
        problem = evidence(rows).complete_error()
        self.assertEqual(problem[1], "nether_death_world_frozen")

    def test_second_death_stuck(self):
        rows = clean_tape()[:-1]
        rows.append(row(60000, "failed", 9999, 2, 1, gap_max=1100,
                        d2r=(2400, -1), verdict="second_death_stuck"))
        problem = evidence(rows, done="second_death_stuck").complete_error()
        self.assertEqual(problem[1], "nether_death_second_stuck")

    def test_travel_rollback_is_named(self):
        """R3: b50_nd4's guest crossing rolled back CLIENT_NO_MEM1 (18)."""
        rows = [row(0, "wait_nether", 100),
                row(24000, "failed", 580, verdict="guest_cross_rolled_back_18")]
        problem = evidence(rows, done="guest_cross_rolled_back_18").complete_error()
        self.assertEqual(problem[1], "nether_death_travel_refused")
        self.assertIn("guest_cross_rolled_back_18", problem[0])

    def test_long_guest_gap_fails(self):
        rows = clean_tape()
        rows[-1]["g_gap_max_ms"] = 7000
        problem = evidence(rows).complete_error()
        self.assertEqual(problem[1], "nether_death_guest_gap")
        self.assertIn("7000", problem[0])

    def test_guest_never_dug_fails(self):
        rows = clean_tape()
        rows[-1]["w_digs"] = [0, 0]
        self.assertEqual(evidence(rows).complete_error()[1],
                         "nether_death_guest_gap")

    # R2: Sol R119's two tapes. Both used to PASS on lifetime totals.
    def test_sol_tape_refused_posts_fails(self):
        """One dig while settling, then every post refused by the mailbox
        through both deaths; the round-1 device never started the gap timer
        (g_gap_max_ms 0), so only the per-window grading can catch it."""
        rows = clean_tape()
        f = rows[-1]
        f.update(g_digs=1, g_dig_posts=1, g_dig_refused=70, g_gap_max_ms=0,
                 w_attempts=[24, 18], w_none=[0, 0], w_digs=[0, 0])
        problem = evidence(rows).complete_error()
        self.assertEqual(problem[1], "nether_death_guest_gap")
        self.assertIn("death 1 window", problem[0])
        # the round-2 device also reports the gap itself
        f.update(g_gap_max_ms=48000)
        self.assertEqual(evidence(rows).complete_error()[1],
                         "nether_death_guest_gap")

    def test_sol_tape_no_target_fails(self):
        """One dig while settling, then no dig target ever again."""
        rows = clean_tape()
        f = rows[-1]
        f.update(g_digs=1, g_dig_posts=1, g_dig_none=70, g_gap_max_ms=0,
                 w_attempts=[24, 18], w_none=[24, 18], w_digs=[0, 0])
        problem = evidence(rows).complete_error()
        self.assertEqual(problem[1], "nether_death_guest_no_evidence")
        self.assertIn("without a target", problem[0])

    def test_one_missing_target_in_second_window_fails(self):
        rows = clean_tape()
        rows[-1]["w_none"] = [0, 1]
        problem = evidence(rows).complete_error()
        self.assertEqual(problem[1], "nether_death_guest_no_evidence")
        self.assertIn("death 2 window", problem[0])

    def test_no_moves_in_a_window_fails(self):
        rows = clean_tape()
        rows[-1]["w_pos"] = [100, 0]
        self.assertEqual(evidence(rows).complete_error()[1],
                         "nether_death_guest_gap")

    def test_round1_rows_without_window_fields_are_invalid(self):
        rows = clean_tape()
        del rows[-1]["w_digs"]
        self.assertEqual(evidence(rows).complete_error()[1],
                         "nether_death_evidence_invalid")

    def test_missing_final_and_malformed(self):
        self.assertEqual(evidence(clean_tape()[:-1]).complete_error()[1],
                         "nether_death_evidence_invalid")
        bad = clean_tape()
        del bad[3]["sim"]
        self.assertEqual(evidence(bad).complete_error()[1],
                         "nether_death_evidence_invalid")
        other = clean_tape()
        other[2]["run_id"] = "someone_else"
        self.assertEqual(evidence(other).complete_error()[1],
                         "nether_death_evidence_invalid")
        self.assertEqual(m.NetherDeathEvidence(RUN).complete_error()[1],
                         "nether_death_evidence_invalid")


class CollectorWiring(unittest.TestCase):
    def test_profile_done_failure_is_classified(self):
        with tempfile.TemporaryDirectory() as td:
            c = m.Collector(m._selftest_args(Path(td), RUN,
                                             m.NETHER_DEATH_PROFILE))
            for r in frozen_tape():
                c.process(r)
            c.process({"event": "profile_done", "run_id": RUN,
                       "status": "host_never_respawned"})
            self.assertTrue(c.done)
            self.assertEqual(c.failure_class, "nether_death_world_frozen")

    def test_other_profiles_ignore_the_rows(self):
        with tempfile.TemporaryDirectory() as td:
            c = m.Collector(m._selftest_args(Path(td), RUN, "split_dims_6m"))
            for r in frozen_tape():
                c.process(r)
            self.assertEqual(c.nether_death.rows, [])


if __name__ == "__main__":
    unittest.main(verbosity=2)
