"""Offline recorded-tail regression; fake host clock, no sockets or native jobs."""
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import wii_telemetry_server as srv
from soak_distance import SoakDistance

TAIL = [json.loads(line) for line in
        (ROOT / 'tests/fixtures/telemetry/zp_shutdown_tail.ndjson').read_text().splitlines()]


class CompletionTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.clock = patch.object(srv.time, 'monotonic', return_value=0.0).start()
        self.addCleanup(patch.stopall)
        self.c = srv.Collector(srv._selftest_args(
            Path(self.temp.name), 'tail', 'heartbeat_selftest', duration=60))
        self.c.profile = dict(self.c.profile, min_hb=1)

    def emit(self, index, **changes):
        event = dict(TAIL[index], run_id='tail', profile=self.c.args.profile)
        if 'build_id' in event:
            event['build_id'] = self.c.args.expected_build
        event.update(changes)
        self.c.process(event)

    def reach_duration(self):
        self.clock.return_value = 10.0
        self.emit(0)
        self.clock.return_value = 60.0
        self.emit(0, tick=394)
        self.c.tick()

    def test_duration_waits_for_recorded_census_and_done(self):
        self.reach_duration()
        self.assertFalse(self.c.done, 'duration cutoff must retain the shutdown tail')
        self.emit(1)
        self.assertFalse(self.c.done)
        self.emit(2)
        self.assertTrue(self.c.pass_reason, self.c.fail_reason)
        self.c.write_result()
        report = json.loads((Path(self.temp.name) / 'PASS.json').read_text())
        self.assertEqual(report['completion_tail']['mem2_census']['mem2_refusals'], 0)

    def test_reordered_done_waits_for_census(self):
        self.reach_duration()
        self.emit(2)
        self.assertFalse(self.c.done)
        self.emit(1)
        self.assertTrue(self.c.pass_reason, self.c.fail_reason)

    def test_done_before_host_duration_still_waits(self):
        self.emit(0)
        self.emit(2)
        self.assertFalse(self.c.done)
        self.emit(1)
        self.assertTrue(self.c.pass_reason, self.c.fail_reason)

    def test_finite_deadline_without_tail(self):
        self.reach_duration()
        self.clock.return_value = 251.0  # first heartbeat10 + duration60 + grace180
        self.c.tick()
        self.assertEqual(self.c.failure_class, 'completion_tail_timeout')
        self.assertIn('mem2_census', self.c.fail_reason)
        self.assertIn('profile_done', self.c.fail_reason)

    def test_stale_gameplay_still_fails(self):
        self.emit(0)
        self.clock.return_value = 6.0
        self.c.tick()
        self.assertEqual(self.c.failure_class, 'heartbeat_stale_after_start')

    def test_failed_done_is_not_hidden(self):
        self.reach_duration()
        self.emit(2, status='checkpoint_drain_failed')
        self.assertEqual(self.c.failure_class, 'profile_done_error')

    def test_missing_status_fails(self):
        self.reach_duration()
        self.emit(2, status=None)
        self.assertEqual(self.c.failure_class, 'profile_done_error')

    def test_foreign_census_does_not_complete(self):
        self.reach_duration()
        self.emit(2)
        self.emit(1, run_id='foreign')
        self.assertFalse(self.c.done)
        self.emit(1)
        self.assertTrue(self.c.pass_reason)

    def test_bad_census_identity_fails(self):
        self.reach_duration()
        self.emit(1, build_id='foreign')
        self.assertEqual(self.c.failure_class, 'build_mismatch')

    def test_refusal_census_fails(self):
        self.reach_duration()
        self.emit(1, mem2_refusals=1)
        self.assertEqual(self.c.failure_class, 'completion_tail_invalid')

    def test_tps_seal_still_required(self):
        self.reach_duration()
        self.c.process(dict(event='tps_window', run_id='tail', kind='single_anchor', settle_ms=5000))
        self.emit(1)
        self.emit(2)
        self.assertFalse(self.c.done)

    def test_tps_at_duration_gets_grace_then_requires_its_seal(self):
        self.clock.return_value = 10.0
        self.emit(0)
        self.c.process(dict(event='tps_window', run_id='tail', kind='single_anchor', settle_ms=5000))
        self.clock.return_value = 60.0
        self.emit(0, tick=394)
        self.c.tick()
        self.clock.return_value = 66.0
        self.c.tick()
        self.assertFalse(self.c.done)
        self.emit(1)
        self.emit(2)
        self.assertFalse(self.c.done)
        self.clock.return_value = 251.0
        self.c.tick()
        self.assertEqual(self.c.failure_class, 'completion_tail_timeout')
        self.assertIn('tps_end', self.c.fail_reason)

    def test_soak_and_release_gate_receive_grace(self):
        for attr, value in (('soak_seconds',60),('release_gate',True)):
            with self.subTest(attr=attr):
                setattr(self.c, attr, value)
                self.reach_duration()
                self.clock.return_value = 66.0
                self.c.tick()
                self.assertFalse(self.c.done)

    def test_checkpoint_missing_rows_remain_required(self):
        self.c.shutdown_required = True
        self.reach_duration()
        self.emit(1)
        self.emit(2)
        self.assertFalse(self.c.done)
        self.clock.return_value = 251.0
        self.c.tick()
        self.assertEqual(self.c.failure_class, 'checkpoint_shutdown_timeout')
        self.assertIn('checkpoint_shutdown_us', self.c.fail_reason)

    def test_earlier_census_cannot_seal_later_heartbeat(self):
        self.reach_duration()
        self.emit(1)
        self.emit(0, up_ms=TAIL[1]['up_ms']+1, tick=395)
        self.emit(2)
        self.assertFalse(self.c.done)
        self.emit(1, up_ms=TAIL[1]['up_ms']+2)
        self.assertTrue(self.c.pass_reason)

    def test_continuing_heartbeats_never_extend_tail_deadline(self):
        self.reach_duration()
        for now in range(61, 251):
            self.clock.return_value = float(now)
            self.emit(0, tick=now+400)
            self.c.tick()
        self.assertEqual(self.c.failure_class, 'completion_tail_timeout')

    def test_embedded_tps_scenarios(self):
        srv.tps_seal_selftest()

    def test_recorded_replay_eof_names_missing_tail(self):
        with tempfile.TemporaryDirectory() as td:
            row = dict(TAIL[0], run_id='tail', profile='heartbeat_selftest', build_id='abc_06.27')
            (Path(td)/'telemetry.ndjson').write_text(json.dumps(row)+'\n')
            args = srv.parse_collector_args(['--profile','heartbeat_selftest','--replay',td])
            original = srv.Collector
            collectors = []
            def capture(args):
                c = original(args)
                collectors.append(c)
                return c
            with patch.object(srv, 'Collector', capture):
                self.assertEqual(srv.replay_run_dir(args), 1)
            self.assertEqual(collectors[0].failure_class, 'completion_tail_incomplete')

    def test_replay_forwards_explicit_flight_mode(self):
        with tempfile.TemporaryDirectory() as td:
            rows = [dict(row, run_id='tail', profile='far_walk_6m') for row in TAIL]
            (Path(td)/'telemetry.ndjson').write_text(''.join(json.dumps(row)+'\n' for row in rows))
            args = srv.parse_collector_args(['--profile','far_walk_6m','--replay',td,
                '--soak-minutes','120','--soak-fly','--expected-build',TAIL[0]['build_id']])
            original = srv.Collector
            collectors = []
            def capture(args):
                c = original(args)
                collectors.append(c)
                return c
            with patch.object(srv, 'Collector', capture):
                self.assertEqual(srv.replay_run_dir(args), 1)  # Three rows are not a soak.
            self.assertEqual(collectors[0].soak_seconds, 7200)
            self.assertEqual(collectors[0].soak_distance.policy, 'fly-s8')


class FlightTests(unittest.TestCase):
    def route(self, speed=4.35, change=None, policy='fly-s8'):
        judge = SoakDistance('far_walk_6m', 1800, policy=policy)
        for t in range(1801):
            event = dict(up_ms=t*1000, x=0, z=t*speed, creative=True, world_loaded=True)
            if change:
                change(event, t)
            judge.note(event)
        return judge

    def test_one_way_flight_has_own_report(self):
        result = self.route().report()
        self.assertEqual(result['status'], 'PASS')
        self.assertEqual(result['mode'], 'creative fly (S8)')
        self.assertEqual(result['policy'], 'fly-s8')
        self.assertEqual(result['min_window_progress_blocks'], 600)
        self.assertEqual(result['windows'][0]['leg'], 'outward flight')

    def test_stationary_slow_and_returning_flight_fail(self):
        for speed in (0, 0.5):
            self.assertIsNotNone(self.route(speed).complete_error())
        self.assertIsNotNone(self.route(change=lambda e,t:e.update(z=4*min(t,1800-t))).complete_error())

    def test_flight_requires_creative_evidence(self):
        self.assertIsNotNone(self.route(change=lambda e,t:e.update(creative=False)).complete_error())

    def test_walking_policy_preserved(self):
        self.assertIsNone(self.route(policy='r5',change=lambda e,t:e.update(z=3*min(t,1800-t))).complete_error())
        self.assertIsNotNone(self.route(policy='legacy-r4',change=lambda e,t:e.update(z=3*min(t,1800-t))).complete_error())

    def test_fly_policy_cannot_be_used_for_split_or_mp(self):
        for profile in ('split_anchor_6m','split_dims_6m','mp_lan_walk_10m'):
            with self.assertRaises(ValueError):
                SoakDistance(profile, 1800, policy='fly-s8')

    def test_collector_flag_and_scope(self):
        args = srv.parse_collector_args(['--profile','far_walk_6m','--soak-minutes','120','--soak-fly'])
        with tempfile.TemporaryDirectory() as td:
            args.out = td
            self.assertEqual(srv.Collector(args).soak_distance.policy, 'fly-s8')
        for flags in ([], ['--profile','far_walk_6m'], ['--profile','split_anchor_6m','--soak-minutes','30']):
            with self.assertRaises(SystemExit):
                srv.parse_collector_args([*flags, '--soak-fly'])


if __name__ == '__main__':
    unittest.main()
