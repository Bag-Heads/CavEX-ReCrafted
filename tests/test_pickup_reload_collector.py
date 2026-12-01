"""pickup_reload_3m (PICKUP-WII-ROW) collector contract.

Grades the fixture tapes in tests/fixtures/pickup_reload (synthetic, plus one
tape the real hook printed on the PC; no real-Wii run exists yet) through
tools/pickup_reload_evidence.py, then through the REAL collector class
(tools/wii_telemetry_server.py) to prove the profile is wired: registered in
PROFILES, pickup_row routed, the FIXED hard-cycle argv run exactly once when
the cut condition is met and the cut certified only by the console going
silent (never by an exit code), the reload leg graded at profile_done against
a cut-leg PASS artifact of the same build. Also pins the device's row format
and constants against the contract.
"""
import copy
import asyncio
import contextlib
import importlib.util
import io
import json
import re
import subprocess
import sys
import tempfile
import threading
import time
import types
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import pickup_reload_evidence as pre  # noqa: E402

_spec = importlib.util.spec_from_file_location(
    'wii_telemetry_server', ROOT / 'tools' / 'wii_telemetry_server.py')
srv = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(srv)

TAPES = ROOT / 'tests' / 'fixtures' / 'pickup_reload'
BUILD = 'abc_06.27'          # srv._selftest_args' expected_build
CUT_UP_MS = 848084142163     # a real Wii heartbeat's RTC-based up_ms
WT = 0                       # index of wt in a row's v


def tape(name):
    return [json.loads(line) for line in
            (TAPES / name).read_text(encoding='utf-8').splitlines() if line]


def hb(up_ms, build=BUILD, run_id='r1'):
    return {'event': 'heartbeat', 'up_ms': up_ms, 'build_id': build,
            'run_id': run_id, 'profile': pre.PROFILE}


def receipt(run_id='r0', **mut):
    """The fixture Shelly receipt (OFF 10.04 s, then ON), optionally mutated."""
    r = json.loads((TAPES / 'receipt_ok.json').read_text(encoding='utf-8'))
    r['run_id'] = run_id
    r.update(mut)
    return r


def short_receipt(run_id='r0', keep=10):
    """The same receipt with the mains restored early (OFF seen < 10 s)."""
    r = receipt(run_id)
    off, on = r['samples'][:keep], dict(r['samples'][-1])
    on['t'] = off[-1]['t'] + 0.6
    on['request_t'] = on['t']
    r['on_request_t'] = off[-1]['t'] + 0.3
    r['on_set_t'] = off[-1]['t'] + 0.4
    r['samples'] = off + [on]
    return r


def cut_evidence(name='cut_pass.ndjson', certify=True):
    ev = pre.PickupReloadEvidence('r0')
    ev.note_heartbeat(hb(CUT_UP_MS, run_id='r0'))
    for r in tape(name):
        ev.note(dict(r, run_id='r0'))
        if ev.cut_due():
            ev.note_cut_started('exit 0: test', receipt=receipt('r0'))
    if certify and ev.cut_pending():
        ev.note_cut_certified(5.2)
    return ev


def cut_artifact(**top):
    """What the collector writes as the cut leg's PASS.json (the graded part)."""
    ev = cut_evidence()
    assert ev.complete_error() is None, ev.complete_error()
    art = {'status': 'PASS', 'profile': pre.PROFILE, 'run_id': 'r0',
           'last_heartbeat': hb(CUT_UP_MS, run_id='r0'),
           'pickup_reload': ev.summary()}
    art.update(top)
    return art


class PickupReloadEvidenceTest(unittest.TestCase):
    def test_cut_leg_pass(self):
        ev = pre.PickupReloadEvidence('r1')
        ev.note_heartbeat(hb(CUT_UP_MS))
        due_at = []
        for r in tape('cut_pass.ndjson'):
            ev.note(r)
            if ev.cut_due():
                due_at.append(r['v'][WT])
                ev.note_cut_started('exit 0: x', receipt=receipt('r1'))
        # Once, at the first DURABLE row after the entity-only write (the row
        # at 1824 still shows the write pending publication).
        self.assertEqual(due_at, [1856])
        # Running the command certifies nothing.
        self.assertFalse(ev.cut_issued)
        self.assertIn('not certified', ev.complete_error())
        ev.note_cut_certified(5.25)
        self.assertIsNone(ev.complete_error())
        s = ev.summary()
        self.assertEqual((s['leg'], s['n'], s['world']), ('cut', 37, '7'))
        self.assertEqual(s['saved_on_ground_wt'], 704)
        self.assertEqual(s['ground_last_wt'], 768)
        self.assertEqual(s['picked_wt'], 800)
        self.assertEqual(s['cut_wt'], 1856)
        self.assertEqual(s['chunk_at_cut'], {'he': 0, 'mod': 0, 'lst': 1811})
        self.assertEqual(s['pickup_chunk_entity_writes_after_pickup'], 1)
        self.assertEqual(s['entity_only_writes'], 5)
        self.assertEqual(s['entity_only_writes_per_sweep'], [2, 3])
        self.assertEqual(s['entity_only_write_max_us'], 41250)
        self.assertTrue(s['cut_issued'])
        self.assertEqual(s['cut_silence_s'], 5.25)
        self.assertEqual(s['cut_receipt'], receipt('r1'))
        self.assertEqual(s['cut_receipt_off_s'], 10.04)
        self.assertEqual(s['last_up_ms'], CUT_UP_MS)

    def test_pc_device_tape_passes(self):
        """Rows the real hook produced on the PC (test_checkpoint_order
        autosave_pickup_row, 200-tick autosave interval)."""
        ev = pre.PickupReloadEvidence('r1')
        for r in tape('pc_cut_pass.ndjson'):
            ev.note(r)
            if ev.cut_due():
                ev.note_cut_started('test', receipt=receipt('r1'))
                break
        ev.note_cut_certified(5.0)
        self.assertIsNone(ev.complete_error())
        s = ev.summary()
        self.assertEqual(s['spawn_wt'], 1)
        self.assertLess(s['saved_on_ground_wt'], s['picked_wt'])
        self.assertLess(s['picked_wt'], s['cut_wt'])
        self.assertEqual((s['chunk_at_cut']['he'], s['chunk_at_cut']['mod']),
                         (0, 0))
        self.assertEqual(s['pickup_chunk_entity_writes_after_pickup'], 1)
        self.assertGreater(s['entity_only_write_max_us'], 0)

    def test_cut_leg_refusals(self):
        def grade(name, done=None):
            ev = cut_evidence(name)
            if done is not None:
                ev.note_profile_done(done)
            return ev, ev.complete_error()
        # PICKUP-CHUNK absent: the clean chunk is never rewritten -> no cut.
        ev, err = grade('cut_no_sweep.ndjson', done='ok')
        self.assertFalse(ev.cut_issued)
        self.assertIn('never durably written', err)
        # Picked up before the chunk was saved with the stack on the ground.
        self.assertIn('before', grade('cut_vacuous.ndjson')[1])
        # R143 P1: picked up while the record was written but NOT yet
        # published (the round-1 hold released on metadata).
        self.assertIn('durably', grade('cut_pending_pickup.ndjson')[1])
        # A block change in the pickup chunk.
        self.assertIn('block change', grade('cut_dirty.ndjson')[1])
        # The console kept running after the command.
        ev = cut_evidence(certify=False)
        ev.note_cut_refuted('the console still sent telemetry')
        self.assertIn('not certified', ev.complete_error())
        self.assertFalse(ev.summary()['cut_issued'])
        # profile_done in the cut leg always fails it, even after the command
        # (a console that says goodbye did not lose power), even certified.
        for certify in (False, True):
            ev = cut_evidence(certify=certify)
            ev.note_profile_done('ok')
            self.assertIn('did not lose power', ev.complete_error())
            self.assertFalse(ev.summary()['cut_issued'])
        # The stream ends before the cut condition.
        ev = pre.PickupReloadEvidence('r1')
        for r in tape('cut_pass.ndjson')[:30]:
            ev.note(r)
        self.assertIsNotNone(ev.complete_error())
        # A save failure in the cut leg.
        ev = pre.PickupReloadEvidence('r1')
        ev.note_save_fail(1)
        for r in tape('cut_pass.ndjson'):
            ev.note(r)
        self.assertFalse(ev.cut_due())
        self.assertIn('save_fail', ev.complete_error())
        # A reload-leg tape graded as a cut leg (stack never spawned).
        self.assertIsNotNone(grade('reload_pass.ndjson', done='ok')[1])
        # Wrong run.
        ev = pre.PickupReloadEvidence('other')
        ev.note(tape('cut_pass.ndjson')[0])
        self.assertIn('run_id', ev.complete_error())

    def test_only_a_shelly_receipt_certifies_the_cut(self):
        """R146 P1: no receipt, no cut -- whatever the stream did afterwards."""
        def started(**kw):
            ev = pre.PickupReloadEvidence('r1')
            for r in tape('cut_pass.ndjson'):
                ev.note(r)
                if ev.cut_due():
                    ev.note_cut_started('exit 0: x', **kw)
            return ev
        self.assertIsNone(pre.validate_receipt(receipt('r1'), 'r1'))
        cases = (
            (dict(receipt=None, launched=False), 'could not be launched'),
            (dict(receipt=receipt('r1'), launched=False), 'could not be launched'),
            (dict(receipt=None), 'no Shelly receipt'),
            (dict(receipt={}), 'no Shelly receipt'),
            (dict(receipt=short_receipt('r1')), 'OFF observed for 9.0 s'),
            (dict(receipt=short_receipt('r1', keep=4)), 'OFF observed for 3.0 s'),
            (dict(receipt=short_receipt('r1', keep=1)), 'no OFF interval'),
            (dict(receipt=receipt('r0')), "is for run 'r0'"),
            (dict(receipt=receipt('r1', action='shelly_off')), 'not a schema-1'),
            (dict(receipt=receipt('r1', on_set_t=None)), 'no power-on'),
            (dict(receipt=receipt('r1', off_set_t=None)), 'malformed'),
            (dict(receipt=receipt('r1', samples=[])), 'no OFF interval'),
        )
        for kw, word in cases:
            ev = started(**kw)
            self.assertFalse(ev.cut_pending(), word)
            # Silence or a socket error afterwards certifies NOTHING.
            ev.note_cut_certified(60.0, 'socket error')
            self.assertFalse(ev.cut_issued, word)
            self.assertFalse(ev.summary()['cut_issued'], word)
            self.assertIn(word, ev.complete_error())
            self.assertIn('power cut not certified', ev.complete_error())
        # Inside the interval: an ON sample, real power draw, a hole, or a
        # final state that is not ON again.
        def mutated(fn):
            r = receipt('r1')
            fn(r['samples'])
            return r
        for fn, word in (
                (lambda x: x[5].update(output=True), 'not off for the whole'),
                (lambda x: x[5].update(apower=13.5), 'not off for the whole'),
                (lambda x: x.__delitem__(slice(3, 8)), 'hole'),
                (lambda x: x[-1].update(output=False), 'not show the plug ON'),
                (lambda x: x[4].update(t=1.0), 'backwards'),
                (lambda x: x[4].update(output='off'), 'malformed')):
            self.assertIn(word, pre.validate_receipt(mutated(fn), 'r1'), word)
            self.assertFalse(started(receipt=mutated(fn)).cut_pending())
        # The plug may answer ON once before it has switched.
        lead = receipt('r1')
        lead['samples'].insert(0, {'t': 5000.11, 'request_t': 5000.11,
                                   'wall': 0.0, 'output': True, 'apower': 13.5,
                                   'raw': {'output': True, 'apower': 13.5}})
        self.assertIsNone(pre.validate_receipt(lead, 'r1'))
        self.assertEqual(pre.MIN_OFF_S, 10.0)

    def test_missing_rows_fail(self):
        """R143 P2: rows must be contiguous at the 32-tick cadence."""
        # Sol's reproduction: two reload rows 680 ticks apart used to be 'ok'.
        rows = tape('reload_pass.ndjson')
        far = copy.deepcopy(rows[0])
        far['v'][WT] += 680
        ev, err = self.grade_reload(rows=[rows[0], far])
        self.assertIn('rows are missing', err)
        self.assertEqual(ev.summary()['verdict'], 'invalid')
        # One dropped row anywhere fails either leg.
        ev, err = self.grade_reload(rows=rows[:7] + rows[8:])
        self.assertIn('rows are missing', err)
        cut = tape('cut_pass.ndjson')
        for drop in (3, 22, 40, len(cut) - 3):
            ev = pre.PickupReloadEvidence('r1')
            for r in cut[:drop] + cut[drop + 1:]:
                ev.note(r)
            self.assertIn('rows are missing', ev.complete_error(), drop)
            self.assertFalse(ev.cut_due())
        # A duplicated row (0 ticks) is not contiguous either.
        ev = pre.PickupReloadEvidence('r1')
        ev.note(cut[0])
        ev.note(cut[0])
        self.assertIn('rows are missing', ev.complete_error())
        self.assertEqual(pre.CADENCE, 32)

    def grade_reload(self, name='reload_pass.ndjson', done='ok', cut=None,
                     save_fail=0, rows=None, boot=True, beat=None, run_id='r1'):
        ev = pre.PickupReloadEvidence(
            run_id, cut_result=cut_artifact() if cut is None else cut)
        if boot:
            ev.note_boot({'event': 'boot', 'run_id': run_id})
        if beat is not False:
            ev.note_heartbeat(beat or hb(CUT_UP_MS + 95000, run_id=run_id))
        for r in (tape(name) if rows is None else rows):
            ev.note(r)
            self.assertFalse(ev.cut_due())  # the reload leg never cuts
        ev.note_save_fail(save_fail)
        if done is not None:
            ev.note_profile_done(done)
        return ev, ev.complete_error()

    def test_reload_leg_pass(self):
        ev, err = self.grade_reload()
        self.assertIsNone(err)
        s = ev.summary()
        self.assertEqual((s['leg'], s['inv'], s['ground'], s['n']),
                         ('reload', 37, 0, 37))
        self.assertEqual(s['verdict'], 'ok')
        self.assertGreaterEqual(s['settle_ticks'], pre.SETTLE_TICKS)
        self.assertEqual(s['cut']['cut_wt'], 1856)
        self.assertEqual(s['fresh_boot'], {
            'boot_event': True, 'build_id': BUILD,
            'first_up_ms': CUT_UP_MS + 95000, 'clock_gap_ms': 95000})

    def test_reload_leg_needs_a_cut_leg_pass_artifact(self):
        """R143 P1: status, profile, run id and build id of the leg-1 file."""
        # Sol's reproduction: a FAIL artifact used to grade 'ok'.
        ev, err = self.grade_reload(cut=cut_artifact(status='FAIL'))
        self.assertIn('not a PASS', err)
        self.assertEqual(ev.summary()['verdict'], 'invalid')
        for top, word in (({'status': None}, 'not a PASS'),
                          ({'profile': 'save_reload_3m'}, 'profile'),
                          ({'last_heartbeat': None}, 'build id'),
                          ({'last_heartbeat': {'build_id': ''}}, 'build id'),
                          ({'run_id': ''}, 'run id'),
                          ({'run_id': 'r1'}, 'run id'),
                          ({'pickup_reload': None}, 'malformed')):
            self.assertIn(word, self.grade_reload(cut=cut_artifact(**top))[1], top)
        # Only the bare evidence block (round 1's input) is not an artifact.
        self.assertIsNotNone(
            self.grade_reload(cut=cut_artifact()['pickup_reload'])[1])
        self.assertIsNotNone(self.grade_reload(cut={})[1])
        # Another build in leg 2.
        self.assertIn('build', self.grade_reload(
            beat=hb(CUT_UP_MS + 95000, build='def_06.28'))[1])
        # The evidence block itself must be a certified cut with its write.
        for mut in ({'cut_issued': False}, {'leg': 'reload'},
                    {'pickup_chunk_entity_writes_after_pickup': 0},
                    {'save_fail': 1}, {'n': 36}, {'error': 'x'},
                    {'last_up_ms': None},
                    # R146: leg 2 needs leg 1's Shelly receipt, valid, for
                    # leg 1's own run id.
                    {'cut_receipt': None}, {'cut_receipt': short_receipt('r0')},
                    {'cut_receipt': receipt('r1')},
                    {'cut_receipt': receipt('r0', on_set_t=None)}):
            art = cut_artifact()
            art['pickup_reload'].update(mut)
            self.assertIsNotNone(self.grade_reload(cut=art)[1], mut)

    def test_reload_leg_needs_a_fresh_boot(self):
        self.assertIn('boot', self.grade_reload(boot=False)[1])
        self.assertIn('heartbeat', self.grade_reload(beat=False)[1])
        # The console clock must be at least the hard cycle's 10 s off time
        # past the cut leg's last heartbeat.
        for gap in (-5, 0, pre.MIN_OFF_MS - 1):
            self.assertIn('no power-off gap', self.grade_reload(
                beat=hb(CUT_UP_MS + gap))[1], gap)
        self.assertIsNone(self.grade_reload(beat=hb(CUT_UP_MS + pre.MIN_OFF_MS))[1])
        self.assertIn('no power-off gap', self.grade_reload(
            beat={'event': 'heartbeat', 'build_id': BUILD})[1])

    def test_reload_leg_refusals(self):
        ev, err = self.grade_reload('reload_dup.ndjson')
        self.assertIn('DUP', err)
        self.assertEqual(ev.summary()['verdict'], 'dup')
        ev, err = self.grade_reload('reload_loss.ndjson')
        self.assertIn('LOSS', err)
        self.assertEqual(ev.summary()['verdict'], 'loss')
        self.assertIn('rolled back',
                      self.grade_reload('reload_rollback.ndjson')[1])
        self.assertIn('world', self.grade_reload('reload_wrong_world.ndjson')[1])
        self.assertIn('profile_done', self.grade_reload(done=None)[1])
        self.assertIsNotNone(self.grade_reload(done='total_cap')[1])
        self.assertIn('save_fail', self.grade_reload(save_fail=2)[1])
        # Too short a settle window after the reload.
        self.assertIn('settle', self.grade_reload(
            rows=tape('reload_pass.ndjson')[:5])[1])
        # World time older than the last on-the-ground row of the cut leg.
        old = cut_artifact()
        old['pickup_reload']['ground_last_wt'] = 4000
        self.assertIn('older', self.grade_reload(cut=old)[1])
        # A cut-leg tape graded as the reload leg.
        self.assertIsNotNone(self.grade_reload('cut_pass.ndjson')[1])

    def test_malformed_rows(self):
        base = tape('cut_pass.ndjson')[0]
        self.assertEqual(len(base['v']), len(pre.INT_KEYS))
        bads = [{k: v for k, v in base.items() if k != 'v'},
                {k: v for k, v in base.items() if k != 'lvl'},
                dict(base, v=base['v'][:-1]), dict(base, v=base['v'] + [0]),
                dict(base, v=[True] + base['v'][1:]),
                dict(base, v=[-1] + base['v'][1:]),
                dict(base, v=dict(zip(pre.INT_KEYS, base['v']))),
                dict(base, lvl='')]
        for bad in bads:
            ev = pre.PickupReloadEvidence('r1')
            ev.note(bad)
            self.assertIn('malformed', ev.complete_error(), bad)
        ev = pre.PickupReloadEvidence('r1')
        ev.note(dict(base, v=[80] + base['v'][1:]))
        ev.note(dict(base, v=[40] + base['v'][1:]))
        self.assertIn('backwards', ev.complete_error())
        # R143 P2: us is a cumulative maximum; it can not fall.
        rows = tape('cut_pass.ndjson')
        low = copy.deepcopy(rows[-1])
        low['v'][-1] -= 1
        ev = pre.PickupReloadEvidence('r1')
        for r in rows[:-1] + [low]:
            ev.note(r)
            if ev.cut_due():
                ev.note_cut_started('x', receipt=receipt('r1'))
        self.assertIn('backwards', ev.complete_error())


class PickupPowerHelperTest(unittest.TestCase):
    def helper(self, source=None):
        bleak = types.ModuleType('bleak')
        bleak.BleakClient = bleak.BleakScanner = object
        helper = types.ModuleType('power_helper_test')
        with mock.patch.dict(sys.modules, bleak=bleak):
            exec(source or (ROOT / 'tools/wii_power_ble.py').read_text(),
                 helper.__dict__)
        return helper

    def exercise(self, problem=None, legacy=False, run_id='r9'):
        """Actual command and polling thread, deterministic clock and fake RPC/BLE.
        The clock only advances when the control thread sleeps; the worker
        acknowledges each tick before the next one. No network is reachable.
        """
        helper = self.helper()
        state = dict(now=1000., on=True, wait_seq=0, stopped=False, next_due=1000.)
        cv = threading.Condition()
        calls, errors = [], []

        class PollEvent:
            def set(self):
                with cv:
                    state['stopped'] = True
                    cv.notify_all()

            def is_set(self):
                return state['stopped']

            def wait(self, seconds):
                with cv:
                    state['wait_seq'] += 1
                    end = state['now'] + (4 if problem == 'slow' else seconds)
                    state['next_due'] = end
                    cv.notify_all()
                    if problem == 'worker':
                        raise RuntimeError('injected poll-worker failure')
                    cv.wait_for(lambda: state['stopped'] or state['now'] >= end, 2)
                    return state['stopped']

        # Replace only the helper's threading namespace, never Python's own Event.
        events = [PollEvent()]
        helper.threading = types.SimpleNamespace(
            Event=lambda: events.pop() if events else threading.Event(),
            Thread=threading.Thread)
        def rpc(command):
            calls.append((command, state['now']))
            if 'Switch.Set' in command:
                on = 'on=true' in command
                if problem == ('on' if on else 'off'):
                    raise OSError('injected %s-command failure' % ('on' if on else 'off'))
                state['on'] = on
                if problem == ('on_rpc' if on else 'off_rpc'):
                    return {'error': {'code': -1, 'message': 'injected RPC refusal'}}
                return {'was_on': not on}
            if problem == 'off_timeout' and not state['on']:
                raise TimeoutError('injected OFF status timeout')
            if problem == 'on_timeout' and state['on']:
                raise TimeoutError('injected ON status timeout')
            if problem == 'socket':
                raise ConnectionResetError('injected status socket error')
            if problem == 'malformed':
                return {'output': 'false'}
            return {'output': state['on'], 'apower': 7.6 if state['on'] else 0.0}

        async def sleep(seconds):
            calls.append(('sleep', seconds))
            if legacy or not hasattr(helper, 'pickup_hard_cycle'):
                state['now'] += seconds
                return
            for _ in range(int(seconds)):
                with cv:
                    # A failed worker need not participate in clock advancement.
                    if problem not in ('worker', 'off', 'off_rpc'):
                        self.assertTrue(cv.wait_for(lambda: state['wait_seq'] > 0, 2))
                    old = state['wait_seq']
                    state['now'] += 1
                    cv.notify_all()
                    if problem not in ('worker', 'off', 'off_rpc') and state['now'] >= state['next_due']:
                        self.assertTrue(cv.wait_for(
                            lambda: state['wait_seq'] > old or state['stopped'], 2))

        async def press():
            calls.append(('press', state['now']))
        helper.shelly, helper.press_once = rpc, press
        helper.time = types.SimpleNamespace(monotonic=lambda: state['now'],
                                            time=lambda: 1794870000. + state['now'])
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / 'receipt.json'
            # On the R148 baseline, run the receipt-aware default to expose its
            # skipped ON/Bot directly; after repair exercise pickup-only dispatch.
            action = 'pickup_hard_cycle' if hasattr(helper, 'pickup_hard_cycle') else 'hard_cycle'
            argv = ['wii_power_ble.py', action, '--receipt', str(path), '--run-id', run_id]
            with mock.patch.object(sys, 'argv', argv), \
                    mock.patch.object(helper.asyncio, 'sleep', sleep), \
                    contextlib.redirect_stdout(io.StringIO()), \
                    contextlib.ExitStack() as stack:
                if problem == 'write':
                    stack.enter_context(mock.patch('builtins.open', side_effect=OSError('injected receipt-write failure')))
                try:
                    asyncio.run(helper.main())
                except (Exception, SystemExit) as exc:
                    errors.append(str(exc))
            got = json.loads(path.read_text()) if path.exists() else None
        return calls, errors, got

    def assert_recovery(self, calls):
        self.assertEqual(sum(x[0] == 'Switch.Set?id=0&on=true' for x in calls), 1, calls)
        self.assertEqual(sum(x[0] == 'press' for x in calls), 1, calls)
        on = next(i for i, x in enumerate(calls) if x[0] == 'Switch.Set?id=0&on=true')
        self.assertLess(on, next(i for i, x in enumerate(calls) if x[0] == 'press'))

    def test_timeout_after_off_always_recovers(self):
        calls, errors, got = self.exercise('off_timeout')
        self.assert_recovery(calls)
        self.assertTrue(errors)
        self.assertIsNotNone(pre.validate_receipt(got, 'r9'))

    def test_timeout_after_on_always_presses(self):
        calls, errors, got = self.exercise('on_timeout')
        self.assert_recovery(calls)
        self.assertTrue(errors)
        self.assertIsNotNone(pre.validate_receipt(got, 'r9'))

    def test_recovery_failures_are_named_and_fail_closed(self):
        for failure, word in (('socket', 'socket'), ('worker', 'worker'),
                              ('write', 'receipt'), ('off', 'off'), ('on', 'on'),
                              ('off_rpc', 'off'), ('on_rpc', 'on command'),
                              ('malformed', 'status')):
            with self.subTest(failure=failure):
                start = time.monotonic()
                calls, errors, got = self.exercise(failure)
                self.assert_recovery(calls)
                self.assertLess(time.monotonic() - start, 5)
                self.assertIn(word, ' '.join(errors).lower())
                self.assertIsNotNone(pre.validate_receipt(got, 'r9'))
                if got:
                    self.assertTrue(got['errors'])

    def test_pickup_positive_and_slow_sampling(self):
        calls, errors, got = self.exercise()
        self.assert_recovery(calls)
        self.assertEqual(errors, [])
        self.assertIsNone(pre.validate_receipt(got, 'r9'))
        self.assertGreaterEqual(pre.receipt_off_seconds(got), 10)
        off = next(x[1] for x in calls if x[0] == 'Switch.Set?id=0&on=false')
        on = next(x[1] for x in calls if x[0] == 'Switch.Set?id=0&on=true')
        self.assertEqual(on - off, 12)
        self.assertEqual([x for x in calls if x[0] == 'sleep'], [('sleep', 12), ('sleep', 5)])
        calls, errors, got = self.exercise('slow')
        self.assert_recovery(calls)
        self.assertTrue(errors)
        self.assertIsNotNone(pre.validate_receipt(got, 'r9'))
        off = next(x[1] for x in calls if x[0] == 'Switch.Set?id=0&on=false')
        on = next(x[1] for x in calls if x[0] == 'Switch.Set?id=0&on=true')
        self.assertEqual(on - off, 12)  # polling never extends the hold

    def test_default_branch_bytes_and_mock_equivalence(self):
        old = subprocess.check_output(['git', 'show', 'f93cd2c59:tools/wii_power_ble.py'], cwd=ROOT)
        new = (ROOT / 'tools/wii_power_ble.py').read_bytes()
        def branch(src):
            start = src.index(b'    elif action == "hard_cycle":')
            return src[start:src.index(b'    elif action == "cycle":', start)]
        self.assertEqual(branch(new), branch(old))
        def trace(src, failure):
            h = self.helper(src.decode())
            calls = []
            def rpc(command):
                calls.append(('rpc', command))
                if 'GetStatus' in command:
                    raise TimeoutError('status must never be consulted')
                if failure and failure in command:
                    raise OSError('injected ' + failure)
                return {'output': 'on=true' in command}
            async def sleep(n):
                calls.append(('sleep', n))
                if failure == 'sleep%d' % n:
                    raise OSError('injected sleep')
            async def press():
                calls.append(('press',))
                if failure == 'press':
                    raise OSError('injected press')
            h.shelly, h.press_once = rpc, press
            out, error = io.StringIO(), None
            with mock.patch.object(sys, 'argv', ['helper', 'hard_cycle']), \
                    mock.patch.object(h.asyncio, 'sleep', sleep), contextlib.redirect_stdout(out):
                try:
                    asyncio.run(h.main())
                except Exception as exc:
                    error = (type(exc).__name__, str(exc))
            return calls, out.getvalue(), error
        for failure in (None, 'on=false', 'on=true', 'sleep10', 'sleep5', 'press'):
            self.assertEqual(trace(new, failure), trace(old, failure))
        self.assertEqual(trace(new, None)[0], [
            ('rpc', 'Switch.Set?id=0&on=false'), ('sleep', 10),
            ('rpc', 'Switch.Set?id=0&on=true'), ('sleep', 5), ('press',)])

    def test_stalled_status_cannot_gate_recovery_or_exit(self):
        h = self.helper()
        entered, release = threading.Event(), threading.Event()
        workers, calls = [], []
        real_thread = threading.Thread
        def thread(**kw):
            t = real_thread(**kw)
            workers.append(t)
            return t
        def rpc(command):
            calls.append(command)
            if 'GetStatus' in command:
                entered.set()
                release.wait(3)
                calls.append('status returned')
                return {'output': False, 'apower': 0.0}
            return {'was_on': True}
        async def sleep(n):
            self.assertTrue(entered.wait(1))
            calls.append(('sleep', n))
        async def press():
            calls.append('press')
        h.shelly, h.press_once = rpc, press
        h._pickup_rpc = rpc
        h.threading = types.SimpleNamespace(Event=threading.Event, Thread=thread)
        try:
            with tempfile.TemporaryDirectory() as td, \
                    mock.patch.object(h.asyncio, 'sleep', sleep), \
                    contextlib.redirect_stdout(io.StringIO()):
                start = time.monotonic()
                with self.assertRaisesRegex(SystemExit, 'shutdown deadline'):
                    asyncio.run(h.pickup_hard_cycle(str(Path(td) / 'r.json'), 'r9'))
                self.assertLess(time.monotonic() - start, 1.5)
                self.assertNotIn('status returned', calls)
                self.assertEqual(calls.count('Switch.Set?id=0&on=true'), 1)
                self.assertEqual(calls.count('press'), 1)
                self.assertEqual([x for x in calls if isinstance(x, tuple)],
                                 [('sleep', 12), ('sleep', 5)])
        finally:
            release.set()
            for t in workers:
                t.join(1)
                self.assertFalse(t.is_alive())

    def test_stalled_off_on_and_ble_have_absolute_deadlines(self):
        for stalled in ('off', 'on', 'status', 'Bot'):
            with self.subTest(stalled=stalled):
                h = self.helper()
                h.PICKUP_RPC_TIMEOUT_S = h.PICKUP_BOT_TIMEOUT_S = 0.02
                release = threading.Event()
                entered = threading.Event()
                threads, calls = [], []
                def rpc(command):
                    calls.append(command)
                    if stalled in ('off', 'on') and command == 'Switch.Set?id=0&on=' + ('false' if stalled == 'off' else 'true'):
                        threads.append(threading.current_thread())
                        release.wait(0.2)  # baseline is bounded by this test, not by product code
                    if 'GetStatus' in command:
                        if stalled == 'status':
                            threads.append(threading.current_thread())
                            entered.set()
                            release.wait(0.2)
                        return {'output': True, 'apower': 7.6}
                    return {'was_on': True}
                async def sleep(n):
                    if stalled == 'status':
                        self.assertTrue(entered.wait(1))
                async def press():
                    calls.append('press')
                    if stalled == 'Bot':
                        threads.append(threading.current_thread())
                        release.wait(0.2)  # resists task cancellation/cleanup
                async def invoke(path):
                    # Outer watchdog cleans up the baseline's unbounded BLE.
                    await asyncio.wait_for(h.pickup_hard_cycle(str(path), 'r9'), 0.2)
                h.shelly, h.press_once = rpc, press
                try:
                    with tempfile.TemporaryDirectory() as td, \
                            mock.patch.object(h.asyncio, 'sleep', sleep), \
                            contextlib.redirect_stdout(io.StringIO()):
                        start = time.monotonic()
                        with self.assertRaisesRegex(SystemExit, 'TimeoutError'):
                            asyncio.run(invoke(Path(td) / 'receipt.json'))
                        self.assertLess(time.monotonic() - start, 0.15)
                        self.assertEqual(calls.count('Switch.Set?id=0&on=true'), 1)
                        self.assertEqual(calls.count('press'), 1)
                finally:
                    release.set()
                    for t in threads:
                        if t is not threading.current_thread():
                            t.join(1)
                            self.assertFalse(t.is_alive())

    def test_receipt_rejects_nonfinite_missing_and_overlapping_evidence(self):
        mutations = [lambda r: r.update(completed=False),
                     lambda r: r.update(errors=['status timeout']),
                     lambda r: r.pop('errors'),
                     lambda r: r.update(run_id='stale'),
                     lambda r: r.update(on_request_t=float('nan')),
                     lambda r: r['samples'][-2].update(t=r['on_request_t']),
                     lambda r: r['samples'][-1].update(request_t=r['on_set_t'] - 1),
                     lambda r: r['samples'][4].pop('apower'),
                     lambda r: r['samples'][4].update(output=None),
                     lambda r: r['samples'][4].pop('raw')]
        for key in ('t', 'request_t', 'wall', 'apower'):
            for value in (float('nan'), float('inf'), -float('inf'), True, 10 ** 1000):
                mutations.append(lambda r, k=key, v=value: r['samples'][4].update({k: v}))
        for mutate in mutations:
            r = receipt('r0')
            mutate(r)
            self.assertIsNotNone(pre.validate_receipt(r, 'r0'), r)
            art = cut_artifact()
            art['pickup_reload']['cut_receipt'] = r
            self.assertIsNotNone(pre.PickupReloadEvidence('r1', cut_result=art).complete_error())


class PickupReloadWiringTest(unittest.TestCase):
    def collector(self, out, argv=None, **kw):
        kw.setdefault('stale_timeout', 0.05)
        args = srv._selftest_args(out, 'r1', pre.PROFILE)
        for k, v in kw.items():
            setattr(args, k, v)
        c = srv.Collector(args)
        if argv is not None:
            # In-process stand-in for the Shelly helper. Nothing a caller of
            # the tools can reach: there is no option that sets this.
            c.pickup_cut_argv = argv
        return c

    def fake_argv(self, c, fixture='receipt_ok.json', code=0):
        """The tests' stand-in for the helper, with the collector's own
        --receipt/--run-id tail (tests/fixtures/pickup_reload/fake_hard_cycle.py)."""
        tail = c.pickup_cut_argv[c.pickup_cut_argv.index('--receipt'):]
        return [sys.executable, str(TAPES / 'fake_hard_cycle.py'),
                'none' if fixture is None else str(fixture)
                if Path(str(fixture)).is_absolute() else str(TAPES / fixture),
                str(code)] + tail

    def cut_collector(self, out, fixture='receipt_ok.json', code=0, **kw):
        c = self.collector(out, pickup_cut=True, **kw)
        c.pickup_cut_argv = self.fake_argv(c, fixture, code)
        return c

    def ran(self, c):
        p = Path(str(c.pickup_cut_receipt_path) + '.ran')
        return p.read_text() if p.exists() else ''

    def feed_until_command(self, c, name='cut_pass.ndjson'):
        last = None
        for r in tape(name):
            c.process(r)
            last = r
            if c.done or c.pickup_cut_done_at is not None:
                break
        return last

    def finish_reload(self, c, name):
        c.process({'event': 'boot', 'run_id': 'r1', 'profile': pre.PROFILE,
                   'build_id': BUILD})
        self.assertTrue(c.pickup_reload.boot_seen)
        beat = hb(CUT_UP_MS + 95000)
        c.pickup_reload.note_heartbeat(beat)
        for r in tape(name):
            c.process(r)
        self.assertFalse(c.done)  # the reload leg ends at profile_done
        c.hb_count, c.world_loaded_seen = int(c.profile['min_hb']), True
        c.last_heartbeat_event = beat
        c.process({'event': 'profile_done', 'status': 'ok', 'run_id': 'r1'})
        self.assertTrue(c.done)

    def test_registered(self):
        prof = srv.PROFILES[pre.PROFILE]
        self.assertEqual(prof['scenario'], 'pickup_reload')
        self.assertFalse(prof['expect_dump'])
        # The collection window must outlive the staged 360 s cut-leg cap.
        self.assertGreater(prof['duration'], 360)
        src = (ROOT / 'source/game/hw_run.c').read_text(encoding='utf-8')
        self.assertIn('case HW_RUN_PROFILE_PICKUP_RELOAD_3M: return "pickup_reload_3m";', src)
        # No code of its own: it shares heartbeat_selftest's arm.
        self.assertRegex(src, r'case HW_RUN_PROFILE_PICKUP_RELOAD_3M:\n#endif\n'
                              r'\s+case HW_RUN_PROFILE_HEARTBEAT_SELFTEST:')

    def test_device_row_matches_contract(self):
        src = (ROOT / 'source/network/server_local.c').read_text(
            encoding='utf-8')
        self.assertIn(r'"{\"event\":\"pickup_row\",\"v\":[' + ','.join(['%u'] * len(pre.INT_KEYS))
                      + r'],"' + '\n\t\t\t "' + r'\"lvl\":\"%.96s\"}"', src)
        # The array's order is the contract's key order.
        self.assertIn('/* v = %s (the contract\'s order) */' % ', '.join(pre.INT_KEYS), src)
        args = re.search(r'\(unsigned\)wt, \(unsigned\)s_pickup_row\.sp, \(unsigned\)inv,\s+'
                         r'\(unsigned\)gnd, \(unsigned\)pc->has_entities, mod,\s+'
                         r'\(unsigned\)lst, \(unsigned\)s_pickup_row\.ew,\s+'
                         r'\(unsigned\)s_pickup_row\.pw, \(unsigned\)s_pickup_row\.us,', src)
        self.assertIsNotNone(args)
        # R143 P1: mod carries the pending publication and the hold waits on it.
        self.assertIn('const unsigned mod = pc->modified | pc->save_pending << 1;', src)
        self.assertIn('if(mod || lst < s_pickup_row.sp)', src)
        # R143 P2: us is a cumulative maximum, cadence is a 32-tick mask.
        self.assertRegex(src, r'if\(us > s_pickup_row\.us\)\s+s_pickup_row\.us = us;')
        self.assertIn('if(s_pickup_row.ticks++ & %du)' % (pre.CADENCE - 1), src)
        hdr = (ROOT / 'source/game/test_profiles.h').read_text(encoding='utf-8')
        self.assertIn('#define PICKUP_ROW_N %d\n' % pre.N, hdr)
        self.assertIn('#define PICKUP_ROW_ID %d ' % pre.ITEM_ID, hdr)
        # Test-profile code only: the shipping build has none of it.
        self.assertEqual(len(re.findall(
            r'#if CW_TEST_PROFILES\n[^#]*pickup_row', src)), 3)
        blocks = ''.join(re.findall(
            r'#if CW_TEST_PROFILES\n.*?\n#e(?:lse|ndif)', src, re.S))
        for token in ('s_pickup_row', 'server_local_pickup_row('):
            self.assertGreater(src.count(token), 0)
            self.assertEqual(src.count(token), blocks.count(token), token)
        self.assertIn('wt < %du' % pre.FRESH_WORLD_TICKS, src)

    def test_the_cut_command_is_fixed_and_shell_free(self):
        """R143 P1: no caller-supplied command, no shell."""
        with tempfile.TemporaryDirectory() as td:
            c = self.collector(Path(td) / 'o', pickup_cut=True)
            self.assertEqual(c.pickup_cut_argv, [
                sys.executable, str(ROOT / 'tools' / 'wii_power_ble.py'),
                'pickup_hard_cycle', '--receipt',
                str(Path(td) / 'o' / 'pickup_cut_receipt.json'),
                '--run-id', 'r1'])
            # A round-1 style command option is not an input any more.
            c = self.collector(Path(td) / 'p', pickup_cut_command='exit 0')
            self.assertFalse(c.pickup_cut)
            self.feed_until_command(c)
            self.assertEqual(c.failure_class, 'pickup_reload_failed')
            self.assertIn('--pickup-cut was not given', c.fail_reason)
        helper = (ROOT / 'tools' / 'wii_power_ble.py').read_text(encoding='utf-8')
        self.assertIn('elif action == "hard_cycle":', helper)
        src = (ROOT / 'tools' / 'wii_telemetry_server.py').read_text(encoding='utf-8')
        body = src[src.index('    def _note_pickup_row('):src.index('    def pass_(')]
        self.assertIn('subprocess.run(self.pickup_cut_argv, shell=False', body)
        self.assertNotIn('shell=True', body)
        self.assertIn('helper_ok = done.returncode == 0', body)
        self.assertNotIn('pickup-cut-command', src)
        self.assertNotIn('pickup_cut_command', src)
        for name in ('run_staged_wii_hardware.ps1', 'collect_staged_wii.ps1',
                     'run_wii_hardware.ps1', 'stage_wii_dol.ps1'):
            self.assertNotIn('PickupCutCommand',
                             (ROOT / 'tools' / name).read_text(encoding='utf-8'))

    def test_cut_needs_the_receipt_and_then_silence(self):
        with tempfile.TemporaryDirectory() as td:
            for code in (0,):
                c = self.cut_collector(Path(td) / ('o%d' % code), code=code)
                last = self.feed_until_command(c)
                self.assertEqual(last['v'][WT], 1856)
                self.assertEqual(self.ran(c), 'cut\n')
                # Receipt valid, command returned: still nothing is passed.
                self.assertFalse(c.done)
                self.assertFalse(c.pickup_reload.cut_issued)
                c.tick()
                self.assertFalse(c.done)  # not silent long enough yet
                time.sleep(0.12)
                c.tick()
                self.assertTrue(c.done)
                self.assertIsNone(c.fail_reason, c.fail_reason)
                self.assertIn('NOT the row verdict', c.pass_reason)
                s = c.pickup_reload.summary()
                self.assertTrue(s['cut_issued'])
                self.assertGreaterEqual(s['cut_silence_s'], 0.05)
                self.assertIn('exit %d' % code, s['cut_detail'])
                self.assertEqual(s['cut_receipt']['run_id'], 'r1')
                self.assertEqual(s['cut_receipt_off_s'], 10.04)
                self.assertEqual(self.ran(c), 'cut\n')  # exactly once

    def test_no_receipt_no_cut(self):
        """R146 P1 (Sol's reproductions): a helper that can not be launched,
        a helper that leaves no receipt followed by silence or a socket
        error, and an OFF interval under 10 s all FAIL the leg by name."""
        with tempfile.TemporaryDirectory() as td:
            short = Path(td) / 'short.json'
            short.write_text(json.dumps(short_receipt()))
            three = Path(td) / 'three.json'
            three.write_text(json.dumps(short_receipt(keep=4)))
            zero = Path(td) / 'zero.json'
            zero.write_text(json.dumps(short_receipt(keep=1)))
            stale = Path(td) / 'stale'
            cases = (
                ('launch', None, 'could not be launched'),
                ('none', None, 'no Shelly receipt'),
                ('short', short, 'OFF observed for 9.0 s'),
                ('three', three, 'OFF observed for 3.0 s'),
                ('zero', zero, 'no OFF interval'),
                ('nonzero', 'receipt_ok.json', 'helper failed'),
            )
            for name, fixture, word in cases:
                for ending in ('silence', 'socket_error'):
                    out = Path(td) / (name + ending)
                    c = self.cut_collector(out, fixture=fixture,
                                           code=3 if name == 'nonzero' else 0)
                    if name == 'launch':
                        c.pickup_cut_argv = [str(Path(td) / 'no_such_helper')] \
                            + c.pickup_cut_argv[1:]
                    self.feed_until_command(c)
                    # Failed at the command: certification was never armed.
                    self.assertTrue(c.done, name)
                    self.assertIsNone(c.pickup_cut_done_at, name)
                    self.assertEqual(c.failure_class, 'pickup_reload_failed')
                    self.assertIn(word, c.fail_reason)
                    self.assertIn('power cut not certified', c.fail_reason)
                    # ...and nothing the stream does afterwards changes that.
                    if ending == 'silence':
                        time.sleep(0.12)
                        c.tick()
                    else:
                        c.finish_tcp_close('', ConnectionResetError('reset'))
                    self.assertIsNone(c.pass_reason, name)
                    self.assertNotEqual(c.write_result(), 0)
                    self.assertFalse((out / 'PASS.json').exists())
                    fail = json.loads((out / 'FAIL.json').read_text(encoding='utf-8'))
                    self.assertFalse(fail['pickup_reload']['cut_issued'])
                    reload = pre.PickupReloadEvidence('r2', cut_result=fail)
                    self.assertIsNotNone(reload.complete_error())
            # A receipt left behind by an earlier cut is deleted before the
            # helper runs: it can not certify this one.
            c = self.cut_collector(stale, fixture=None)
            stale.mkdir(exist_ok=True)
            c.pickup_cut_receipt_path.write_text(json.dumps(receipt('r1')))
            self.feed_until_command(c)
            self.assertIn('no Shelly receipt', c.fail_reason)
            c.finish_tcp_close('', ConnectionResetError('reset'))
            c.write_result()
            fail = json.loads((stale / 'FAIL.json').read_text())
            self.assertIsNotNone(pre.PickupReloadEvidence('r2', cut_result=fail).complete_error())

    def test_cut_refuted_when_the_console_keeps_running(self):
        with tempfile.TemporaryDirectory() as td:
            # Lines buffered before the cut may still drain right after it...
            c = self.cut_collector(Path(td) / 'a', stale_timeout=30)
            self.feed_until_command(c)
            nxt = tape('cut_pass.ndjson')[-1]
            c.process(nxt)
            self.assertFalse(c.done)
            # ...but a line later than the drain window means it never lost
            # power, valid receipt or not (wrong plug, wrong console).
            c.pickup_cut_done_at -= srv.PICKUP_CUT_DRAIN_S + 1
            c.process({'event': 'update_worst', 'run_id': 'r1'})
            self.assertEqual(c.failure_class, 'pickup_reload_failed')
            self.assertIn('still sent telemetry', c.fail_reason)
            self.assertFalse(c.pickup_reload.summary()['cut_issued'])
            # An orderly socket close after the command: the game exited.
            c = self.cut_collector(Path(td) / 'b', stale_timeout=30)
            self.feed_until_command(c)
            c.finish_tcp_close('')
            self.assertEqual(c.failure_class, 'pickup_reload_failed')
            self.assertIn('in order', c.fail_reason)
            # A socket error WITH a valid receipt ends the leg (the receipt
            # certifies; the dead socket is only the silence).
            c = self.cut_collector(Path(td) / 'c', stale_timeout=30)
            self.feed_until_command(c)
            c.finish_tcp_close('', ConnectionResetError('reset'))
            self.assertIsNone(c.fail_reason, c.fail_reason)
            self.assertTrue(c.pickup_reload.summary()['cut_issued'])
            # profile_done after the command: it said goodbye, it saved.
            c = self.cut_collector(Path(td) / 'd', stale_timeout=30)
            self.feed_until_command(c)
            c.hb_count, c.world_loaded_seen = int(c.profile['min_hb']), True
            c.process({'event': 'profile_done', 'status': 'ok', 'run_id': 'r1'})
            self.assertEqual(c.failure_class, 'pickup_reload_failed')
            self.assertIn('did not lose power', c.fail_reason)

    def test_cut_leg_failures(self):
        with tempfile.TemporaryDirectory() as td:
            # The device finishes (and saves) before any cut.
            c = self.cut_collector(Path(td) / 'c')
            for r in tape('cut_no_sweep.ndjson'):
                c.process(r)
            self.assertFalse(c.done)
            self.assertIsNone(c.pickup_cut_done_at)
            c.hb_count, c.world_loaded_seen = int(c.profile['min_hb']), True
            c.process({'event': 'profile_done', 'status': 'ok',
                       'run_id': 'r1'})
            self.assertEqual(c.failure_class, 'pickup_reload_failed')
            self.assertIn('never durably written', c.fail_reason)
            # The round-1 hold: pickup while the publication is pending.
            c = self.cut_collector(Path(td) / 'd')
            self.feed_until_command(c, 'cut_pending_pickup.ndjson')
            self.assertEqual(c.failure_class, 'pickup_reload_failed')
            self.assertIsNone(c.pickup_cut_done_at)
            # A dropped row.
            c = self.cut_collector(Path(td) / 'e')
            rows = tape('cut_pass.ndjson')
            for r in rows[:10] + rows[11:]:
                c.process(r)
            self.assertEqual(c.failure_class, 'pickup_reload_failed')
            self.assertIn('rows are missing', c.fail_reason)
            self.assertIsNone(c.pickup_cut_done_at)

    def test_two_legs_chain_through_the_result_files(self):
        """Cut leg -> its PASS.json on disk -> reload leg -> the row's PASS.json."""
        with tempfile.TemporaryDirectory() as td:
            cut_out, reload_out = Path(td) / 'cut', Path(td) / 'reload'
            args = srv._selftest_args(cut_out, 'r0', pre.PROFILE,
                                      pickup_cut=True, stale_timeout=0.05)
            c = srv.Collector(args)
            beat = hb(CUT_UP_MS, run_id='r0')
            c.pickup_reload.note_heartbeat(beat)
            c.last_heartbeat_event = beat
            def actual_command(argv, **kw):
                self.assertEqual(argv, c.pickup_cut_argv)
                self.assertFalse(kw['shell'])
                calls, errors, got = PickupPowerHelperTest().exercise(run_id='r0')
                self.assertEqual(errors, [])
                c.pickup_cut_receipt_path.write_text(json.dumps(got))
                return subprocess.CompletedProcess(argv, 0, 'mock plug/BLE; actual pickup command', '')
            with mock.patch.object(srv.subprocess, 'run', actual_command):
                for r in tape('cut_pass.ndjson'):
                    c.process(dict(r, run_id='r0'))
                    if c.pickup_cut_done_at is not None:
                        break
            time.sleep(0.12)
            c.tick()
            self.assertIsNone(c.fail_reason, c.fail_reason)
            self.assertEqual(c.write_result(), 0)
            cut = json.loads((cut_out / 'PASS.json').read_text(encoding='utf-8'))
            self.assertEqual((cut['status'], cut['profile'], cut['run_id']),
                             ('PASS', pre.PROFILE, 'r0'))
            self.assertEqual(cut['last_heartbeat']['build_id'], BUILD)
            self.assertEqual(cut['pickup_reload']['leg'], 'cut')
            self.assertEqual(cut['pickup_reload']['world'], '7')
            self.assertEqual(cut['pickup_reload']['last_up_ms'], CUT_UP_MS)
            # R146: the Shelly receipt travels in the leg-1 PASS.json.
            self.assertEqual(cut['pickup_reload']['cut_receipt']['action'], 'pickup_hard_cycle')
            self.assertGreaterEqual(cut['pickup_reload']['cut_receipt_off_s'], 10)
            self.assertIsNone(cut['pickup_reload']['error'])

            c = self.collector(reload_out,
                               pickup_cut_result=str(cut_out / 'PASS.json'))
            self.finish_reload(c, 'reload_pass.ndjson')
            self.assertIsNone(c.fail_reason, c.fail_reason)
            self.assertEqual(c.write_result(), 0)
            row = json.loads((reload_out / 'PASS.json').read_text(encoding='utf-8'))
            block = row['pickup_reload']
            self.assertEqual((block['leg'], block['verdict'], block['inv'],
                              block['ground']), ('reload', 'ok', pre.N, 0))
            self.assertEqual(block['cut']['cut_wt'], 1856)
            self.assertEqual(block['fresh_boot']['clock_gap_ms'], 95000)

            # A dup after the same cut leaves FAIL.json, never PASS.json.
            dup_out = Path(td) / 'dup'
            c = self.collector(dup_out,
                               pickup_cut_result=str(cut_out / 'PASS.json'))
            self.finish_reload(c, 'reload_dup.ndjson')
            self.assertNotEqual(c.write_result(), 0)
            self.assertFalse((dup_out / 'PASS.json').exists())
            fail = json.loads((dup_out / 'FAIL.json').read_text(encoding='utf-8'))
            self.assertEqual(fail['failure_class'], 'pickup_reload_failed')
            self.assertEqual(fail['pickup_reload']['verdict'], 'dup')

            # R143 P1: that FAIL.json (or a PASS of another profile) is no
            # leg-1 input: a clean reload tape must still fail.
            other = Path(td) / 'other.json'
            other.write_text(json.dumps(dict(cut, profile='save_reload_3m')))
            # R146: nor is a leg-1 PASS whose receipt is gone or too short.
            bare, brief = Path(td) / 'bare.json', Path(td) / 'brief.json'
            bare.write_text(json.dumps(dict(cut, pickup_reload=dict(
                cut['pickup_reload'], cut_receipt=None))))
            brief.write_text(json.dumps(dict(cut, pickup_reload=dict(
                cut['pickup_reload'], cut_receipt=short_receipt('r0')))))
            for bad in (dup_out / 'FAIL.json', other, bare, brief,
                        Path(td) / 'nope.json'):
                c = self.collector(Path(td) / ('x_' + bad.stem),
                                   pickup_cut_result=str(bad))
                self.finish_reload(c, 'reload_pass.ndjson')
                self.assertEqual(c.failure_class, 'pickup_reload_failed', bad)
            # Both legs at once is a usage error.
            c = self.collector(Path(td) / 'y', pickup_cut=True,
                               pickup_cut_result=str(cut_out / 'PASS.json'))
            self.assertIsNotNone(c.pickup_reload.complete_error())

    def test_staging_tools_know_the_profile(self):
        for name in ('stage_wii_dol.ps1', 'run_staged_wii_hardware.ps1',
                     'collect_staged_wii.ps1', 'validate_wii_pass.ps1'):
            text = (ROOT / 'tools' / name).read_text(encoding='utf-8')
            self.assertIn('"pickup_reload_3m"', text, name)
        stage = (ROOT / 'tools/stage_wii_dol.ps1').read_text(encoding='utf-8')
        self.assertRegex(stage, r'"pickup_reload_3m" \{ if\(\$AutoloadName\) \{ 90 \} else \{ 360 \} \}')
        for name in ('run_staged_wii_hardware.ps1', 'collect_staged_wii.ps1'):
            text = (ROOT / 'tools' / name).read_text(encoding='utf-8')
            self.assertIn('[switch]$PickupCut,', text, name)
            self.assertIn('PickupCutResult', text, name)
        collect = (ROOT / 'tools/collect_staged_wii.ps1').read_text(
            encoding='utf-8')
        self.assertIn('if($PickupCut) { $args += "--pickup-cut" }', collect)
        self.assertIn('--pickup-cut-result', collect)


if __name__ == '__main__':
    unittest.main()
