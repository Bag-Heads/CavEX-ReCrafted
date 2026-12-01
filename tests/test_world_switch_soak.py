"""World-switch soak rejects incomplete cycles and short duration offline."""
import copy
import sys
import unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import save_reload_evidence as sre


def tape():
    rows = sre.sample_run()
    # First ordinary proof is followed by a second real save-and-close.
    for row in rows:
        row.update(cycle=1, cycles=50)
    verdict = rows.pop()
    extra = ('close_pause_open', 'close_exit_focused', 'close_save_quit_clicked',
             'cycle_closed')
    for marker in extra:
        rows.append(dict(event='save_reload_phase', run_id='r1', cycle=1,
                         cycles=50, seq=len(rows)+1, marker=marker, ms=65000))
    verdict.update(saves=2, closed=True, ms=65000)
    rows.append(verdict)
    for cycle in range(2, 51):
        markers = ('create_world', 'world_loaded_1', 'pause_open', 'exit_focused',
                   'save_quit_clicked', 'cycle_closed')
        for seq, marker in enumerate(markers, 1):
            rows.append(dict(event='save_reload_phase', run_id='r1', cycle=cycle,
                             cycles=50, seq=seq, marker=marker, ms=cycle*65000))
        rows.append(dict(event='save_reload', schema=1, run_id='r1', cycle=cycle,
                         cycles=50, status='ok', phase='done', ms=cycle*65000,
                         closed=True, client_loads=1, server_loads=cycle+1,
                         saves=cycle+1, after_loads=cycle, applied=1))
    rows.append(dict(event='save_reload_phase', run_id='r1', cycle=50, cycles=50,
                     marker='soak_done', ms=3600000))
    return rows


def grade(rows, seconds=3600):
    evidence = sre.SaveReloadEvidence('r1', seconds)
    for row in rows:
        evidence.note(row)
    evidence.note_profile_done('ok')
    return evidence.complete_error()


class WorldSwitchSoakTest(unittest.TestCase):
    def test_fifty_distinct_create_save_close_cycles_pass(self):
        self.assertIsNone(grade(tape()))

    def test_missing_cycle_fails(self):
        self.assertIsNotNone(grade([r for r in tape() if r['cycle'] != 27]))

    def test_final_world_not_closed_fails(self):
        rows = tape()
        rows[-2]['closed'] = False
        self.assertIsNotNone(grade(rows))

    def test_missing_published_save_fails(self):
        rows = tape()
        rows[-2]['saves'] -= 1
        self.assertIsNotNone(grade(rows))

    def test_early_completion_fails(self):
        rows = tape()
        rows[-1]['ms'] = 3599999
        self.assertIsNotNone(grade(rows))

    def test_first_fixture_proof_still_required(self):
        rows = tape()
        next(r for r in rows if r['event'] == 'save_reload')['after']['inv'] = 'f'*16
        self.assertIsNotNone(grade(rows))

    def test_missing_final_duration_marker_fails(self):
        self.assertIsNotNone(grade(tape()[:-1]))

    def test_duplicate_cycle_verdict_fails(self):
        rows = tape()
        rows.insert(-1, copy.deepcopy(rows[-2]))
        self.assertIsNotNone(grade(rows))

    def test_ordinary_tape_does_not_certify_soak(self):
        self.assertIsNotNone(grade(sre.sample_run()))


if __name__ == '__main__':
    unittest.main(verbosity=2)
