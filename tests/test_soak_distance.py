"""Offline walking-proof regressions; no device, network or build required."""
import math
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from soak_distance import SoakDistance


class DistanceTests(unittest.TestCase):
    def trace(self, profile='far_walk_6m', seconds=1800, change=None, times=None,
              policy='legacy-r4'):
        judge = SoakDistance(profile, seconds, policy=policy)
        for t in range(seconds + 1) if times is None else times:
            beat = dict(up_ms=round(t * 1000), world_loaded=True,
                        x=0, z=3*t, anchor_measuring=True, anchor_sep=256)
            if profile == 'mp_lan_walk_10m':
                beat['dim_v0'] = 0
            if profile == 'split_anchor_6m':
                beat.update(anchor_sep=0, gx=256, gz=3*t)
            if profile == 'split_dims_6m':
                beat.update(dim_v0=0, dim_v1=-1, gx=1000, gz=1000+3*t,
                            dims_active=True, dims_phase='across')
            if change:
                change(beat, t)
            judge.note(beat)
        return judge

    def test_steady_outward_all_routes(self):
        for profile in ('far_walk_6m', 'split_anchor_6m',
                        'split_dims_6m', 'mp_lan_walk_10m'):
            with self.subTest(profile=profile):
                self.assertEqual(self.trace(profile).report()['status'], 'PASS')

    def test_policy_is_predeclared_before_hardware(self):
        report = self.trace().report()
        self.assertEqual(report['min_window_progress_blocks'], 600)
        self.assertEqual(report['window_seconds'], 300)
        self.assertEqual(report['stall_seconds'], 60)
        self.assertEqual(report['progress_epsilon_blocks'], 1)

    def test_failed_window_still_reports_later_valid_maximum(self):
        report = self.trace(change=lambda b, t: b.update(z=t)).report()
        self.assertEqual(report['status'], 'FAIL')
        self.assertEqual(report['players']['0']['0']['max_displacement_blocks'], 1800)

    def test_stuck_despite_good_five_minute_average(self):
        def stuck(b, t):
            b['z'] = 4 * (t if t < 400 else 400 if t < 470 else t-70)
        self.assertIn('stall', self.trace(change=stuck).complete_error())

    def test_circle_and_slow_drift_fail(self):
        for change in (lambda b, t: b.update(x=40*math.sin(t/20), z=40*math.cos(t/20)),
                       lambda b, t: b.update(z=0.5*t)):
            self.assertEqual(self.trace(change=change).report()['status'], 'FAIL')

    def test_early_stall_cannot_be_erased_by_late_motion(self):
        self.assertIn('stall', self.trace(change=lambda b, t: b.update(
            z=0 if t <= 61 else 4*(t-61))).complete_error())

    def test_no_s1_return_leg(self):
        report = self.trace(change=lambda b, t: b.update(
            z=3*t if t <= 900 else 3*(1800-t))).report()
        self.assertEqual(report['status'], 'FAIL')
        self.assertTrue(all(w['leg'] == 'outward' for w in report['windows']))

    def test_jitter_crosses_window_boundary(self):
        times = [0] + [t+0.2 for t in range(1, 1800)] + [1800]
        report = self.trace(times=times).report()
        self.assertEqual(report['status'], 'PASS')
        self.assertEqual(len(report['windows']), 6)
        for window in report['windows']:
            self.assertAlmostEqual(window['progress_blocks'], 900)

    def test_stalled_final_partial_window_fails(self):
        self.assertIsNotNone(self.trace(seconds=660, change=lambda b, t: b.update(
            z=3*min(t, 600))).complete_error())

    def test_terminal_two_second_cadence_slack(self):
        self.assertEqual(self.trace(seconds=660, times=range(659)).report()['status'], 'PASS')

    def test_missing_terminal_evidence_fails(self):
        self.assertEqual(self.trace(times=range(1701)).report()['status'], 'FAIL')

    def test_completion_drain_does_not_add_motion(self):
        judge = self.trace()
        judge.note(dict(up_ms=1800200, world_loaded=False, x=0, z=0))
        self.assertEqual(judge.report()['status'], 'PASS')

    def test_missing_dimension_for_mp_fails_closed(self):
        judge = SoakDistance('mp_lan_walk_10m', 1800)
        judge.note(dict(up_ms=0, x=0, z=0))
        self.assertIn('dimension', judge.complete_error())

    def test_missing_guest_dimension_fails_closed(self):
        self.assertIn('dimension', self.trace('split_dims_6m', change=lambda b, t:
                      b.pop('dim_v1')).complete_error())

    def test_dimension_offset_is_never_walking(self):
        def portal(b, t):
            b.update(dim_v0=0 if t < 900 else -1, z=8000 if t < 900 else 1000)
        report = self.trace('mp_lan_walk_10m', change=portal).report()
        self.assertEqual(report['status'], 'FAIL')
        self.assertEqual(report['players']['0']['0']['max_displacement_blocks'], 0)
        self.assertEqual(report['players']['0']['-1']['max_displacement_blocks'], 0)

    def test_reenter_dimension_resets_origin(self):
        def reenter(b, t):
            b.update(dim_v0=-1 if 600 <= t < 700 else 0,
                     z=3*t+(10000 if t >= 700 else 0))
        report = self.trace('mp_lan_walk_10m', change=reenter).report()
        self.assertEqual(report['status'], 'PASS')
        self.assertEqual(report['players']['0']['0']['segments'], 2)
        self.assertLess(report['players']['0']['0']['max_displacement_blocks'], 4000)

    def test_player_two_and_host_are_both_measured(self):
        report = self.trace('split_dims_6m').report()
        self.assertEqual(report['players']['0']['0']['max_displacement_blocks'], 5400)
        self.assertEqual(report['players']['1']['-1']['max_displacement_blocks'], 5400)

    def test_stationary_host_cannot_borrow_guest_progress(self):
        self.assertEqual(self.trace('split_dims_6m', change=lambda b, t:
                         b.update(z=0)).report()['status'], 'FAIL')

    def test_stationary_guest_cannot_borrow_host_progress(self):
        self.assertEqual(self.trace('split_dims_6m', change=lambda b, t:
                         b.update(gz=1000)).report()['status'], 'FAIL')

    def test_lost_final_dimension_arrangement_fails(self):
        def leave(b, t):
            if t >= 1750:
                b.update(dim_v0=-1, dim_v1=0, dims_active=False, dims_phase='host_trip')
        self.assertEqual(self.trace('split_dims_6m', change=leave).report()['status'], 'FAIL')

    def test_wrong_final_sample_cannot_use_terminal_slack(self):
        def leave(b, t):
            if t == 1800:
                b.update(dim_v0=-1, dim_v1=0, dims_active=False, dims_phase='host_trip')
        self.assertEqual(self.trace('split_dims_6m', change=leave).report()['status'], 'FAIL')

    def test_setup_clock_does_not_shorten_split_measurement(self):
        times = range(1851)
        def setup(b, t):
            b['anchor_measuring'] = t >= 50
            b['anchor_ms'] = max(0, (t-50)*1000)
        report = self.trace('split_anchor_6m', change=setup, times=times).report()
        self.assertEqual(report['status'], 'PASS')
        self.assertEqual(report['players']['0']['0']['observed_seconds'], 1800)

    def test_portal_setup_unload_does_not_contaminate_across_segment(self):
        def setup(b, t):
            if t < 100:
                b.update(dim_v0=-1, dim_v1=0, dims_active=False,
                         dims_phase='host_trip', world_loaded=t != 50)
        self.assertEqual(self.trace('split_dims_6m', change=setup).report()['status'], 'PASS')

    def test_actual_guest_schema_has_coordinates_without_guest_flag(self):
        report = self.trace('split_anchor_6m', change=lambda b, t:
                            b.update(gx=256, gz=3*t)).report()
        self.assertIn('1', report['players'])
        self.assertEqual(report['players']['1']['0']['max_displacement_blocks'], 5400)

    def test_real_s2_diverging_players_keep_actual_separation_floor(self):
        report = self.trace('split_anchor_6m', change=lambda b, t:
                            b.update(anchor_sep=0, gx=0, gz=-3*t)).report()
        self.assertEqual(report['status'], 'PASS')
        self.assertEqual(report['actual_anchor_separation']['max_blocks'], 10800)
        self.assertGreaterEqual(report['actual_anchor_separation']['after_setup_min_blocks'], 256)

    def test_real_s2_stationary_guest_fails_even_if_separation_grows(self):
        report = self.trace('split_anchor_6m', change=lambda b, t:
                            b.update(anchor_sep=0, gx=0, gz=0)).report()
        self.assertEqual(report['status'], 'FAIL')
        self.assertIn('stall', report['error'])

    def test_real_s2_colocated_walkers_cannot_borrow_synthetic_separation(self):
        report = self.trace('split_anchor_6m', change=lambda b, t:
                            b.update(anchor_sep=256, gx=0, gz=3*t)).report()
        self.assertEqual(report['status'], 'FAIL')
        self.assertIn('separation', report['error'])

    def test_real_s2_reconvergence_after_setup_fails(self):
        report = self.trace('split_anchor_6m', change=lambda b, t:
                            b.update(gx=256 if t < 1700 else 250)).report()
        self.assertEqual(report['status'], 'FAIL')
        self.assertIn('separation', report['error'])

    def test_synthetic_only_s2_is_a_labelled_failure(self):
        def synthetic(b, t):
            b.pop('gx')
            b.pop('gz')
            b['anchor_sep'] = 256
        report = self.trace('split_anchor_6m', change=synthetic).report()
        self.assertEqual(report['status'], 'FAIL')
        self.assertIn('guest position', report['error'])
        self.assertIn('synthetic', report['anchor_evidence'])

    def test_same_dimension_jump_is_rejected_and_not_counted(self):
        judge = self.trace(change=lambda b, t: b.update(z=3*t+(10000 if t >= 30 else 0)))
        self.assertIn('jump', judge.complete_error())
        self.assertLess(judge.report()['max_displacement_blocks'], 100)

    def test_unload_cannot_hide_teleport(self):
        def unload(b, t):
            b.update(world_loaded=t != 100, z=3*t+(10000 if t > 100 else 0))
        self.assertEqual(self.trace(change=unload).report()['status'], 'FAIL')

    def test_invalid_time_position_and_gap_fail(self):
        for change in (lambda b, t: b.update(up_ms=-1 if t == 30 else t*1000),
                       lambda b, t: b.update(x=float('nan') if t == 30 else 0),
                       lambda b, t: b.update(up_ms=t*1000+(6000 if t >= 30 else 0))):
            with self.subTest(change=change):
                self.assertEqual(self.trace(change=change).report()['status'], 'FAIL')

    def test_nonwalking_profiles_are_stationary(self):
        judge = SoakDistance('perf_stress_5m', 1800)
        self.assertIsNone(judge.complete_error())
        self.assertEqual(judge.report()['mode'], 'stationary fixture')

    def test_r5_is_local_default_and_mp_retains_legacy_policy(self):
        for profile in ('far_walk_6m', 'split_anchor_6m', 'split_dims_6m'):
            self.assertEqual(SoakDistance(profile, 1800).policy, 'r5')
        self.assertEqual(SoakDistance('mp_lan_walk_10m', 1800).policy, 'legacy-r4')
        with self.assertRaises(ValueError):
            SoakDistance('far_walk_6m', 1800, policy='unknown')

    def test_r5_loop_and_slow_walk_do_not_need_radial_windows(self):
        for change in (lambda b, t: b.update(x=40*math.sin(t/20), z=40*math.cos(t/20)),
                       lambda b, t: b.update(z=0.5*t)):
            report = self.trace(change=change, policy='r5').report()
            self.assertEqual(report['status'], 'PASS')
            self.assertIsNone(report['min_window_progress_blocks'])
            self.assertEqual(report['stall_seconds'], 30)
            self.assertTrue(all(w['required_blocks'] is None for w in report['windows']))
            self.assertIn('declared spawn', report['native_route_prerequisites'])

    def test_r5_thirty_second_boundary_and_late_motion(self):
        for stop, status in ((30, 'PASS'), (31, 'FAIL')):
            def move(b, t):
                b['z'] = max(0, t-stop+1)
            report = self.trace(change=move, policy='r5').report()
            self.assertEqual(report['status'], status)
            if status == 'FAIL':
                self.assertIn('>30s', report['error'])

    def test_r5_sub_block_jitter_cannot_hide_stall(self):
        report = self.trace(change=lambda b, t: b.update(z=0.4*(t % 2)),
                            policy='r5').report()
        self.assertEqual(report['status'], 'FAIL')
        self.assertIn('stall', report['error'])

    def test_r5_return_leg_is_movement_and_stationary_guest_still_fails(self):
        self.assertEqual(self.trace(policy='r5', change=lambda b, t: b.update(
            z=3*t if t <= 900 else 3*(1800-t))).report()['status'], 'PASS')
        report = self.trace('split_dims_6m', policy='r5', change=lambda b, t:
                            b.update(gz=1000)).report()
        self.assertEqual(report['status'], 'FAIL')
        self.assertIn('stall', report['error'])

    def test_r5_movement_does_not_erase_jump_or_missing_body(self):
        for change in (lambda b, t: b.update(z=3*t+(10000 if t >= 30 else 0)),
                       lambda b, t: b.pop('gx')):
            report = self.trace('split_anchor_6m', policy='r5', change=change).report()
            self.assertEqual(report['status'], 'FAIL')

    # S3DIM: retained real-Wii split_dims_6m 30 min tapes (heartbeats projected
    # to the keys the judge reads; tests/fixtures/soakdim/README.json).
    def tape(self, run, change=None):
        import json
        path = Path(__file__).resolve().parent / 'fixtures' / 'soakdim' / (run + '_beats.ndjson')
        beats = [json.loads(line) for line in path.read_text().splitlines()]
        beats = change(beats) or beats if change else beats
        judge = SoakDistance('split_dims_6m', 1800)
        for beat in beats:
            judge.note(beat)
        return judge.report()

    @staticmethod
    def transfer_index(beats):
        hits = [i for i, b in enumerate(beats) if b.get('dim_v1') == -128
                and b.get('anchor_measuring') is True]
        assert len(hits) == 1 and beats[hits[0]]['dims_phase'] == 'hold'
        return hits[0]

    def test_s3dim_guest_transfer_hold_beat_breaks_segment_on_real_tapes(self):
        report = self.tape('b66_s3')
        self.assertEqual((report['status'], report['guest_transfer_beats']), ('PASS', 1))
        self.assertAlmostEqual(report['max_displacement_blocks'], 3723.3, delta=0.1)
        for run in ('b39_s3', 'b41_s3'):
            report = self.tape(run)
            self.assertEqual((report['status'], report['guest_transfer_beats']), ('PASS', 0))

    def test_s3dim_two_hold_beats_pass_three_fail(self):
        def repeat(count):
            def change(beats):
                i = self.transfer_index(beats)
                step = (beats[i+1]['up_ms']-beats[i]['up_ms'])//(count+1)
                beats[i+1:i+1] = [dict(beats[i], up_ms=beats[i]['up_ms']+step*n)
                                  for n in range(1, count)]
            return change
        report = self.tape('b66_s3', repeat(2))
        self.assertEqual((report['status'], report['guest_transfer_beats']), ('PASS', 2))
        report = self.tape('b66_s3', repeat(3))
        self.assertEqual(report['status'], 'FAIL')
        self.assertIn('dimension', report['error'])

    def test_s3dim_every_other_no_view_beat_still_fails(self):
        def edit(**values):
            def change(beats):
                i = self.transfer_index(beats)
                for key, value in values.items():
                    if value is None:
                        beats[i].pop(key, None)
                    else:
                        beats[i][key] = value
            return change
        def across(beats):  # a -128 beat inside the graded leg
            i = self.transfer_index(beats) + 600
            assert beats[i]['dims_phase'] == 'across' and beats[i]['dim_v1'] == -1
            beats[i] = dict(beats[i], dim_v1=-128, views_live=1)
            del beats[i]['gx'], beats[i]['gz']
        def host(beats):
            beats[self.transfer_index(beats)]['dim_v0'] = -128
        for change in (across, host, edit(dims_phase='across'), edit(dims_phase='guest_trip'),
                       edit(srv_dim_guest=-128), edit(srv_dim_guest=None), edit(srv_dim_guest=1),
                       edit(srv_dim_guest=True), edit(views_live=2), edit(views_live=None),
                       edit(views_live=True), edit(gx=-268.4), edit(gz=10.0),
                       edit(dim_v1=None), edit(dim_v1=-127), edit(dim_v1=-128.0)):
            report = self.tape('b66_s3', change)
            self.assertEqual(report['status'], 'FAIL')
            self.assertIn('dimension', report['error'])

    def test_s3dim_other_profiles_never_accept_a_no_view_beat(self):
        def hole(b, t):
            if t == 900:
                b.update(dim_v1=-128, views_live=1, srv_dim_guest=-1, dims_phase='hold')
                b.pop('gx', None), b.pop('gz', None)
        for profile in ('split_anchor_6m', 'mp_lan_walk_10m'):
            judge = self.trace(profile, change=hole, policy=None)
            judge.required_players.add(1)
            self.assertNotEqual(judge.report()['status'], 'PASS')
            self.assertEqual(judge.guest_transfer_beats, 0)


if __name__ == '__main__':
    unittest.main()
