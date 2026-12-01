"""split_menus_perf_5m (SPLITMENU-PERF) collector contract.

Grades tools/split_menus_perf_evidence.py on its canonical tape, on the tapes
the REAL phase driver formatted (tests/fixtures/split_menus_perf/device_*.ndjson,
written by tests/test_split_menus_perf_script.c with SMP_TAPE_DIR set; no
real-Wii run exists yet) and on every mutation that must be refused; then
feeds a device tape through the REAL collector class
(tools/wii_telemetry_server.py) to prove the profile is wired: registered in
PROFILES, rows routed, graded at profile_done, the numbers in PASS.json. Also
pins the contract's constants against the device header, and that NO
frame-time budget is graded (the threshold is the lead's decision): only the
stall watchdog's own 3000 ms bound fails a run.
"""
import copy
import importlib.util
import json
import re
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import split_menus_perf_evidence as smp  # noqa: E402

_spec = importlib.util.spec_from_file_location(
    'wii_telemetry_server', ROOT / 'tools' / 'wii_telemetry_server.py')
srv = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(srv)

TAPES = ROOT / 'tests' / 'fixtures' / 'split_menus_perf'
BUILD = 'abc_06.27'  # srv._selftest_args' expected_build


def tape(name):
    return [json.loads(line) for line in
            (TAPES / name).read_text(encoding='utf-8').splitlines() if line]


def grade(rows, run_id='r1', done='ok'):
    ev = smp.SplitMenusPerfEvidence(run_id)
    for r in rows:
        ev.note(r)
    if done is not None:
        ev.note_profile_done(done)
    return ev


def reseq(rows):
    for k, r in enumerate(rows):
        r['seq'] = k + 1
    return rows


def window_index(rows, mode, menu):
    for k, r in enumerate(rows):
        if (r['marker'], r['mode'], r['menu']) == ('window', mode, menu):
            return k
    raise AssertionError((mode, menu))


class SplitMenusPerfEvidenceTest(unittest.TestCase):
    def assertRefused(self, rows, text, done='ok', run_id='r1'):
        problem = grade(rows, run_id, done).complete_error()
        self.assertIsNotNone(problem, 'the tape was accepted')
        self.assertIn(text, problem)

    def test_canonical_tape_passes(self):
        for creative in (False, True):
            ev = grade(smp.sample_run(creative=creative))
            self.assertIsNone(ev.complete_error())
            s = ev.summary()
            self.assertIsNone(s['error'])
            self.assertEqual(s['creative'], creative)
            self.assertEqual(len(s['windows']), 12)
            self.assertEqual([(w['mode'], w['menu']) for w in s['windows']],
                             [(m, n) for m in smp.MODES for n in smp.MENUS])
            self.assertEqual(s['windows'][1]['open'],
                             ['creative' if creative else 'inventory', 'none'])
            self.assertEqual(len(s['vs_ingame']), 10)
            self.assertFalse(s['budget_graded'])

    def test_device_tapes_pass(self):
        """Rows the real driver formatted satisfy the contract as they are."""
        for name, creative in (('device_survival.ndjson', False),
                               ('device_creative.ndjson', True)):
            ev = grade(tape(name), run_id='run-1')
            self.assertIsNone(ev.complete_error(), name)
            s = ev.summary()
            self.assertEqual(s['creative'], creative)
            w = s['windows'][8]  # split / chest
            self.assertEqual((w['mode'], w['menu'], w['views']),
                             ('split', 'chest', 2))
            self.assertEqual(w['open'], ['chest', 'chest'])
            self.assertEqual((w['frames'], w['p50_us'], w['p95_us'],
                              w['max_us'], w['mean_us']),
                             (670, 16500, 32500, 250000, 17925))
            self.assertEqual((w['gpu_mean_us'], w['vsync_mean_us'],
                              w['cpu_mean_us']), (1000, 5000, 11925))
            self.assertEqual(w['clicks'], 3)
            self.assertEqual(w['hist'], [[32, 603], [64, 66], [200, 1]])
            # the simulated clock ran by the frame times: the row agrees
            # with itself to the microsecond
            self.assertEqual(w['frames'] * w['mean_us'] // 1000, 12009)
            self.assertEqual(w['hold_ms'], 12010)
            self.assertEqual(s['fixture']['large_chest'], [12, 4, 23])
            # the chest draws 3 more calls than that mode's ingame baseline
            d = [x for x in s['vs_ingame']
                 if (x['mode'], x['menu']) == ('split', 'chest')][0]
            self.assertEqual(d['d_calls'], 3)
            self.assertEqual(d['d_mean_us'], 0)

    def test_stale_pane_is_reported_not_graded(self):
        """A menu already up in a pane when the split appeared (the first PC
        run: the container the host closed full screen) is a product finding.
        The measurement still passes; the block and the log say so loudly."""
        ev = grade(tape('device_stale_pane.ndjson'), run_id='run-1')
        self.assertIsNone(ev.complete_error())
        s = ev.summary()
        self.assertEqual(s['stale_pane'], ['dispenser', 'none'])
        self.assertTrue(s['stale_pane_found'])
        self.assertIn('NOTE: a menu was already up in a pane', ev.table()[0])
        clean = grade(tape('device_survival.ndjson'), run_id='run-1')
        self.assertEqual(clean.summary()['stale_pane'], ['none', 'none'])
        self.assertFalse(clean.summary()['stale_pane_found'])
        self.assertNotIn('NOTE', clean.table()[0])
        rows = smp.sample_run()
        del rows[13]['stale_pane']
        self.assertRefused(rows, 'split_ready without stale_pane')
        rows = smp.sample_run()
        rows[13]['stale_pane'] = ['dispenser', 'bogus']
        self.assertRefused(rows, 'split_ready without stale_pane')

    def test_device_fail_tape_names_the_reason(self):
        ev = grade(tape('device_fail_guest_open.ndjson'), run_id='run-1',
                   done='open_timeout')
        problem = ev.complete_error()
        self.assertIn('device failed: open_timeout at step open', problem)
        self.assertIn('split bag', problem)
        s = ev.summary()
        self.assertEqual(s['fail']['reason'], 'open_timeout')
        self.assertEqual(s['fail']['open'], ['inventory', 'none'])
        # the seven windows measured before the failure are still reported
        self.assertEqual(len(s['windows']), 7)

    def test_no_frame_time_budget_is_graded(self):
        """A slow console still PASSES: the rows are numbers, not a verdict."""
        rows = smp.sample_run()
        for r in rows:
            if r['marker'] == 'window':
                r['frames'] = 120                     # 10 frames a second
                r['frame_us'] = [100000, 100000, 2999999, 100000]
                r['hist'] = [[199, 119], [200, 1]]
        ev = grade(rows)
        self.assertIsNone(ev.complete_error())
        self.assertEqual(ev.summary()['windows'][0]['fps_mean'], 10.0)

    def test_stall_watchdog_bound_fails(self):
        rows = smp.sample_run()
        rows[window_index(rows, 'split', 'large_chest')]['frame_us'][2] = smp.STALL_US
        self.assertRefused(rows, 'stall watchdog bound')
        self.assertEqual(smp.STALL_US, 3000000)
        wd = (ROOT / 'source/platform/watchdog.h').read_text(encoding='utf-8')
        self.assertIn('3000 ms', wd)

    def test_every_menu_must_be_opened(self):
        for mode in smp.MODES:
            for menu in smp.MENUS:
                rows = smp.sample_run()
                k = window_index(rows, mode, menu)
                del rows[k - 1:k + 1]  # its open marker and its window
                self.assertRefused(reseq(rows), 'where %s/%s was due' % (mode, menu)
                                   if (mode, menu) != ('split', 'dispenser')
                                   else 'done after 11 of 12 windows')

    def test_truncated_tapes_name_what_is_missing(self):
        rows = smp.sample_run()
        self.assertRefused(rows[:1], 'missing the full/ingame menu window', done=None)
        self.assertRefused(rows[:13], 'missing the split/ingame menu window', done=None)
        self.assertRefused(rows[:-1], 'no done row', done=None)
        self.assertRefused(rows, 'profile_done missing', done=None)
        self.assertRefused([], 'no run_begin row', done=None)
        self.assertRefused(rows, "profile_done status 'total_timeout'",
                           done='total_timeout')

    def test_lost_or_reordered_rows(self):
        rows = smp.sample_run()
        del rows[5]  # a row lost on the wire: the seq shows it
        self.assertRefused(rows, 'a row was lost or repeated')
        rows = smp.sample_run()
        rows[3], rows[4] = rows[4], rows[3]
        self.assertRefused(rows, 'a row was lost or repeated')
        rows = smp.sample_run()
        k = window_index(rows, 'full', 'chest')
        del rows[k - 1]  # the window without its open marker
        self.assertRefused(reseq(rows), 'window full/chest without its open marker')
        rows = smp.sample_run()
        rows = [r for r in rows if r['marker'] != 'split_ready']
        self.assertRefused(reseq(rows), 'before split_ready')
        rows = smp.sample_run()
        rows.append(dict(rows[1], seq=len(rows) + 1))
        self.assertRefused(rows, 'after the run ended')

    def test_wrong_menu_observed(self):
        rows = smp.sample_run()
        k = window_index(rows, 'split', 'chest')
        rows[k]['open'] = ['chest', 'none']  # player 2's pane shows nothing
        self.assertRefused(rows, "need views 2 open ['chest', 'chest']")
        rows = smp.sample_run()
        k = window_index(rows, 'full', 'large_chest')
        rows[k - 1]['open'] = ['chest', 'none']  # a single chest opened instead
        self.assertRefused(rows, "open full/large_chest")
        rows = smp.sample_run()
        k = window_index(rows, 'full', 'furnace')
        rows[k]['views'] = 2  # the full-screen half must be one view
        self.assertRefused(rows, 'need views 1')
        # a creative world's bag is the picker, never the survival inventory
        rows = smp.sample_run(creative=True)
        k = window_index(rows, 'split', 'bag')
        rows[k]['open'] = ['inventory', 'inventory']
        self.assertRefused(rows, "open ['creative', 'creative']")
        rows = smp.sample_run()
        rows[0]['creative'] = True  # ... and the other way round
        self.assertRefused(rows, "open ['creative', 'none']")

    def test_window_row_must_be_consistent(self):
        def mutated(**change):
            rows = smp.sample_run()
            rows[window_index(rows, 'split', 'furnace')].update(change)
            return rows
        self.assertRefused(mutated(frames=719), 'histogram holds 720 frames')
        self.assertRefused(mutated(frames=10, hist=[[33, 10]]), 'only 10 frames measured')
        self.assertRefused(mutated(hold_ms=11000), 'hold of 11000 ms')
        self.assertRefused(mutated(frame_us=[34000, 17000, 40000, 17000]),
                           'not ordered p50 <= p95 <= max')
        self.assertRefused(mutated(calls=[160, 151, 153]), 'draw counts are not ordered')
        self.assertRefused(mutated(hist=[[400, 720]]), 'malformed histogram')
        self.assertRefused(mutated(bin_us=1000), 'malformed row')
        self.assertRefused(mutated(mem1='lots'), 'malformed row')
        rows = mutated()
        del rows[window_index(rows, 'split', 'furnace')]['frame_us']
        problem = grade(rows).complete_error()
        self.assertIn('window split/furnace: malformed row', problem)
        # one bad row is one error: the dispenser after it is still judged
        self.assertNotIn('dispenser', problem)

    def test_window_numbers_must_agree_with_each_other(self):
        """Round 2 (Astra r1 false PASS): hold, frames, mean, max, p50, p95
        and the histogram describe the same frames, so each is checked
        against the others. Every tape below was accepted before."""
        def all_windows(**change):
            rows = smp.sample_run()
            for r in rows:
                if r['marker'] == 'window':
                    r.update(copy.deepcopy(change))
            return rows

        def one_window(**change):
            rows = smp.sample_run()
            rows[window_index(rows, 'split', 'large_chest')].update(change)
            return rows
        # Astra 1: all twelve windows with zero frame times
        self.assertRefused(all_windows(frame_us=[0, 0, 0, 0], hist=[[0, 720]]),
                           'no measured frame time')
        self.assertRefused(all_windows(frame_us=[0, 0, 0, 0]),
                           'no measured frame time')
        # Astra 2: 60 x 16,700 us (about one second) claimed as a 12 s hold
        self.assertRefused(all_windows(frames=60, hist=[[33, 60]]),
                           'frames x mean = 1002000 us is not the 12016 ms hold')
        # Astra 3: 500 us percentiles against a 16.5-17.0 ms histogram
        self.assertRefused(all_windows(frame_us=[500, 500, 16950, 16700]),
                           'p50 500 us, the histogram says 17000 us')
        rows = one_window(frame_us=[17000, 500, 16950, 16700])
        self.assertRefused(rows, 'p95 500 us, the histogram says 17000 us')
        # the mean must lie inside what the histogram allows ...
        rows = one_window(hist=[[20, 720]])  # 10.0-10.5 ms frames, mean 16.7 ms
        self.assertRefused(rows, 'is outside what the histogram allows')
        # ... and so must the hold: twice the frames at the same mean
        rows = one_window(frames=1440, hist=[[33, 1440]])
        self.assertRefused(rows, 'is not the 12016 ms hold')
        # the maximum is the highest frame of the histogram
        rows = one_window(frame_us=[17000, 17000, 40000, 16700])
        self.assertRefused(rows, "max 40000 us is not in the histogram's highest bin 33")
        rows = one_window(frame_us=[17000, 17000, 9000, 16700])
        self.assertRefused(rows, 'max 9000 us')
        # an overflow frame needs a maximum of at least 100 ms
        rows = one_window(frames=720, hist=[[33, 719], [200, 1]],
                          frame_us=[17000, 17000, 50000, 16700])
        self.assertRefused(rows, "max 50000 us is not in the histogram's highest bin 200")
        # a consistent row with a real spike passes: the device's own rule
        ok = one_window(frames=706, hist=[[33, 705], [200, 1]],
                        frame_us=[17000, 17000, 250000, 17030])
        self.assertIsNone(grade(ok).complete_error())
        # the pure helper agrees with the driver's percentile on its own tape
        for r in tape('device_survival.ndjson'):
            if r['marker'] == 'window':
                self.assertEqual(smp.stats_problems(
                    r['frames'], r['hold_ms'], r['frame_us'], r['hist'],
                    r['hist_more']), [])

    def test_truncated_histogram_has_one_valid_shape(self):
        """Round 3 (Astra r2 false PASS): hist_more is not a way around the
        histogram. The device lists its used bins in rising order and leaves
        frames out only ABOVE a full row of 64 bins; p50 is always inside the
        listed bins, and a p95 above them is bounded by the next bins and the
        maximum."""
        # Astra: every window of the committed device tape with an EMPTY
        # histogram, all frames "left out", p50 = p95 = 0
        rows = tape('device_survival.ndjson')
        for r in rows:
            if r['marker'] == 'window':
                r['hist'], r['hist_more'] = [], r['frames']
                r['frame_us'][0] = r['frame_us'][1] = 0
        self.assertIn('leaves 670 frames out; the device leaves frames out only '
                      'above a full row of 64 bins',
                      grade(rows, run_id='run-1').complete_error())
        # ... and one window alone is enough to fail the run
        rows = tape('device_survival.ndjson')
        k = window_index(rows, 'split', 'furnace')
        rows[k]['hist'], rows[k]['hist_more'] = [], rows[k]['frames']
        rows[k]['frame_us'][0] = rows[k]['frame_us'][1] = 0
        self.assertIn('window split/furnace: histogram lists 0 bins',
                      grade(rows, run_id='run-1').complete_error())
        # Astra: the one-bin variant with impossible 500 us percentiles
        rows = smp.sample_run()
        rows[window_index(rows, 'full', 'chest')].update(
            hist=[[33, 1]], hist_more=719, frame_us=[500, 500, 16950, 16700])
        self.assertRefused(rows, 'window full/chest: histogram lists 1 bins and '
                                 'leaves 719 frames out')

        def truncated(**change):
            """A VALID truncated row: bins 10..73 with 10 frames each (bin
            start + 100 us), 80 more frames of 40,100 us in bin 80."""
            row = dict(frames=720, hold_ms=16552,
                       hist=[[b, 10] for b in range(10, 74)], hist_more=80,
                       frame_us=[23000, 40500, 40100, 22988])
            row.update(change)
            rows = smp.sample_run()
            rows[window_index(rows, 'split', 'large_chest')].update(row)
            return rows
        self.assertIsNone(grade(truncated()).complete_error())
        # frames may be left out only above a FULL row
        short = [[b, 10] for b in range(10, 73)]
        self.assertRefused(truncated(hist=short, hist_more=90),
                           'histogram lists 63 bins and leaves 90 frames out')
        # ... and never above the overflow bin
        top = [[b, 10] for b in range(137, 201)]
        self.assertRefused(truncated(hist=top),
                           'histogram lists 64 bins and leaves 80 frames out')
        # a p95 above the listed bins is bounded: not below them ...
        self.assertRefused(truncated(frame_us=[23000, 500, 40100, 22988]),
                           'p95 500 us is not a bin above the listed ones')
        self.assertRefused(truncated(frame_us=[23000, 37000, 40100, 22988]),
                           'p95 37000 us is not a bin above the listed ones')
        # ... not past the maximum, and a real bin edge
        self.assertRefused(truncated(frame_us=[23000, 41500, 40100, 22988]),
                           'p95 41500 us is not a bin above the listed ones')
        self.assertRefused(truncated(frame_us=[23000, 40100, 40100, 22988]),
                           'p95 40100 us is not a bin above the listed ones')
        # p50 inside the listed bins is still exact
        self.assertRefused(truncated(frame_us=[500, 40500, 40100, 22988]),
                           'p50 500 us, the histogram says 23000 us')
        # a row that cannot show where half its frames are is no evidence
        thin = [[b, 5] for b in range(10, 74)]
        self.assertRefused(truncated(hist=thin, hist_more=400,
                                     frame_us=[40500, 40500, 40100, 31577],
                                     hold_ms=22736 - 5000),
                           'the listed bins hold too few frames to verify p50')
        # the maximum is still bounded from below by the left-out frames
        self.assertRefused(truncated(frame_us=[23000, 40500, 36000, 22988]),
                           'max 36000 us is below frames the row did not list')
        # the left-out frames' overflow case: p95 = the exact maximum
        over = truncated(frame_us=[23000, 250000, 250000, 46299],
                         hold_ms=17000)
        problem = grade(over).complete_error()
        self.assertNotIn('p95', problem or '')

    def test_robot_presses_are_part_of_the_contract(self):
        rows = smp.sample_run()
        rows[window_index(rows, 'full', 'chest')]['clicks'] = 2
        self.assertRefused(rows, 'need the 3-click triple')
        rows = smp.sample_run()
        rows[window_index(rows, 'split', 'ingame')]['presses'] = 4
        self.assertRefused(rows, 'the baseline must have no presses')
        rows = smp.sample_run()
        rows[window_index(rows, 'split', 'dispenser')]['items'] = [35, 0]
        self.assertRefused(rows, 'an empty menu was measured')
        rows = smp.sample_run()
        rows[0]['items'] = [0, 0]
        self.assertRefused(rows, "the host's bag was not filled")
        # a container's clicks must be transactions the server accepted
        rows = smp.sample_run()
        rows[window_index(rows, 'split', 'chest')]['accepts'] = [3, 0]
        self.assertRefused(rows, 'window split/chest: no server-accepted transaction')
        rows = smp.sample_run()
        rows[window_index(rows, 'full', 'furnace')]['accepts'] = [0, 0]
        self.assertRefused(rows, 'window full/furnace: no server-accepted transaction')
        # ... the bag is not held to it (the creative picker's Take is no click)
        rows = smp.sample_run(creative=True)
        rows[window_index(rows, 'split', 'bag')]['accepts'] = [0, 0]
        self.assertIsNone(grade(rows).complete_error())

    def test_identity(self):
        rows = smp.sample_run()
        self.assertRefused(rows, 'run_id mismatch', run_id='other')
        rows = smp.sample_run()
        rows[2]['schema'] = 2
        self.assertRefused(rows, 'unknown schema')
        rows = smp.sample_run()
        rows[0]['hold_ms'] = 5000
        self.assertRefused(rows, "differ from the contract's")
        # rows of other events are not this contract's
        ev = smp.SplitMenusPerfEvidence('r1')
        ev.note({'event': 'heartbeat', 'run_id': 'r1'})
        self.assertEqual(ev.seq, 0)

    def test_contract_constants_match_the_device(self):
        head = (ROOT / 'source/game/split_menus_perf_script.h').read_text(
            encoding='utf-8')
        src = (ROOT / 'source/game/split_menus_perf_script.c').read_text(
            encoding='utf-8')

        def define(name):
            m = re.search(r'#define %s (\d+)u' % name, head)
            self.assertIsNotNone(m, name)
            return int(m.group(1))
        self.assertEqual(define('SMP_HOLD_MS'), smp.HOLD_MS)
        self.assertEqual(define('SMP_HOLD_GRACE_MS'), smp.HOLD_GRACE_MS)
        self.assertEqual(define('SMP_HIST_BIN_US'), smp.BIN_US)
        self.assertEqual(define('SMP_HIST_BINS'), smp.HIST_BINS)
        self.assertEqual(define('SMP_HIST_ROW_MAX'), smp.HIST_ROW_MAX)
        self.assertIn('#define SMP_PROFILE "%s"' % smp.PROFILE, head)
        # the device's total cap fires inside its 300 s profile window
        self.assertLess(define('SMP_TOTAL_MS'), 300000)
        names = re.search(r'MENU_NAMES\[SMP_MENU_COUNT\] = \{([^}]*)\}', src)
        self.assertEqual(tuple(re.findall(r'"([a-z_]+)"', names.group(1))), smp.MENUS)
        names = re.search(r'MODE_NAMES\[SMP_MODE_COUNT\] = \{([^}]*)\}', src)
        self.assertEqual(tuple(re.findall(r'"([a-z_]+)"', names.group(1))), smp.MODES)
        names = re.search(r'OPEN_NAMES\[SMP_OPEN_COUNT\] = \{([^}]*)\}', src)
        self.assertEqual(tuple(re.findall(r'"([a-z_]+)"', names.group(1))), smp.OPEN_KINDS)
        for marker in ('run_begin', 'split_ready', 'open', 'window', 'done', 'fail'):
            self.assertIn('"%s"' % marker, src)
        self.assertIn('{\\"event\\":\\"%s\\",\\"schema\\":1,' % smp.EVENT, src)
        # the triple the contract counts
        triple = re.search(r'TRIPLE\[\] = \{([^}]*)\}', src).group(1)
        self.assertEqual(triple.count('SMP_BTN_CLICK'), smp.CLICKS)


class SplitMenusPerfWiringTest(unittest.TestCase):
    def collector(self, out):
        args = srv._selftest_args(out, 'run-1', smp.PROFILE)
        args.stale_timeout = 0.05
        return srv.Collector(args)

    def finish(self, c, status='ok'):
        beat = {'event': 'heartbeat', 'up_ms': 200000, 'build_id': BUILD,
                'run_id': 'run-1', 'profile': smp.PROFILE}
        c.hb_count, c.world_loaded_seen = int(c.profile['min_hb']), True
        c.last_heartbeat_event = beat
        c.process({'event': 'profile_done', 'status': status, 'run_id': 'run-1'})

    def test_registered(self):
        prof = srv.PROFILES[smp.PROFILE]
        self.assertEqual(prof['scenario'], 'split_menus_perf')
        self.assertFalse(prof['expect_dump'])
        # The collection window must outlive the device's 300 s profile.
        self.assertGreater(prof['duration'], 300)
        src = (ROOT / 'source/game/hw_run.c').read_text(encoding='utf-8', errors='replace')
        self.assertIn('case HW_RUN_PROFILE_SPLIT_MENUS_PERF_5M: return "split_menus_perf_5m";', src)
        self.assertRegex(src, r'case HW_RUN_PROFILE_SPLIT_MENUS_PERF_5M:\n'
                              r'\t\t\tcfg->duration_seconds = 300;')

    def test_device_tape_through_the_collector_passes(self):
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / 'run'
            c = self.collector(out)
            for r in tape('device_survival.ndjson'):
                c.process(copy.deepcopy(r))
                self.assertFalse(c.done)  # only profile_done ends the run
            self.finish(c)
            self.assertTrue(c.done)
            self.assertIsNone(c.fail_reason, c.fail_reason)
            self.assertEqual(c.write_result(), 0)
            got = json.loads((out / 'PASS.json').read_text(encoding='utf-8'))
            self.assertEqual((got['status'], got['profile']), ('PASS', smp.PROFILE))
            block = got['split_menus_perf']
            self.assertIsNone(block['error'])
            self.assertEqual(len(block['windows']), 12)
            self.assertFalse(block['budget_graded'])
            self.assertEqual(block['windows'][9]['menu'], 'large_chest')
            self.assertEqual(block['windows'][9]['mean_us'], 17925)

    def test_device_failure_through_the_collector_fails(self):
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / 'run'
            c = self.collector(out)
            for r in tape('device_fail_guest_open.ndjson'):
                c.process(copy.deepcopy(r))
            self.finish(c, status='open_timeout')
            self.assertTrue(c.done)
            self.assertIsNotNone(c.fail_reason)
            self.assertNotEqual(c.write_result(), 0)
            got = json.loads((out / 'FAIL.json').read_text(encoding='utf-8'))
            self.assertEqual(got['status'], 'FAIL')
            self.assertEqual(got['split_menus_perf']['fail']['reason'], 'open_timeout')
            self.assertIn('open_timeout', json.dumps(got))

    def test_a_missing_menu_cannot_pass(self):
        """profile_done "ok" alone never certifies: every menu row is needed."""
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / 'run'
            c = self.collector(out)
            rows = tape('device_survival.ndjson')
            k = window_index(rows, 'split', 'large_chest')
            for r in reseq(rows[:k - 1] + rows[k + 1:]):
                c.process(r)
            self.finish(c)
            self.assertTrue(c.done)
            self.assertIsNotNone(c.fail_reason)
            self.assertNotEqual(c.write_result(), 0)
            got = json.loads((out / 'FAIL.json').read_text(encoding='utf-8'))
            self.assertEqual(c.failure_class, 'split_menus_perf_failed')
            self.assertEqual(got['failure_class'], 'split_menus_perf_failed')
            self.assertIn('large_chest', got['split_menus_perf']['error'])

    def test_other_profiles_ignore_the_rows(self):
        with tempfile.TemporaryDirectory() as td:
            args = srv._selftest_args(Path(td) / 'run', 'run-1', 'heartbeat_selftest')
            c = srv.Collector(args)
            for r in tape('device_survival.ndjson')[:3]:
                c.process(r)
            self.assertEqual(c.split_menus_perf.seq, 0)
            self.assertIsNone(c.fail_reason)

    def test_only_the_profile_arms_the_robot(self):
        """Inert unless armed: main.c arms the driver, its pointer answer and
        the server fixture in ONE place, behind the profile, in test-profile
        builds only; nothing else calls the arms."""
        main = (ROOT / 'source/main.c').read_text(encoding='utf-8', errors='replace')
        self.assertEqual(main.count('split_menus_perf_arm(&'), 1)
        self.assertEqual(main.count('server_local_split_menus_perf_arm('), 1)
        self.assertEqual(main.count('input_pointer_set_script(split_menus_perf_pointer_script)'), 1)
        block = re.search(
            r'#if CW_TEST_PROFILES\n(?:(?!#endif).)*?if\(hw_run\.enabled\n'
            r'\s+&& hw_run\.profile == HW_RUN_PROFILE_SPLIT_MENUS_PERF_5M\) \{\n'
            r'(?P<body>(?:(?!#endif).)*?)#endif', main, re.S)
        self.assertIsNotNone(block)
        for call in ('split_menus_perf_arm(&',
                     'server_local_split_menus_perf_arm(SMP_RIG_FOLDER)',
                     'input_pointer_set_script(split_menus_perf_pointer_script)',
                     # the F3 text is off for the measured run, whatever the card says
                     'hw_run_config_set_string(&gstate.config_user, "debug.overlay",'):
            self.assertIn(call, block.group('body'))
        # the per-frame step is not even called unless the driver is armed
        self.assertRegex(main, r'if\(split_menus_perf_armed\(\)\)\n\s+smp_frame\(')
        for rel in ('source/network/server_local.c', 'source/game/menu_autopilot.c',
                    'source/platform/wii/gfx.c', 'source/platform/pc/gfx.c'):
            text = (ROOT / rel).read_text(encoding='utf-8', errors='replace')
            self.assertNotIn('split_menus_perf_arm(', text.replace(
                'server_local_split_menus_perf_arm(', ''), rel)
        # the server fixture ticks only behind its armed flag
        server = (ROOT / 'source/network/server_local.c').read_text(
            encoding='utf-8', errors='replace')
        self.assertRegex(server, r'if\(!loading && __atomic_load_n\(&s_smp_fixture, '
                                 r'__ATOMIC_RELAXED\) == 1u\)\n\s+server_local_split_menus_perf_tick\(s\);')
        self.assertEqual(server.count('server_local_split_menus_perf_tick(s)'), 1)

    def test_staging_tools_know_the_profile(self):
        for name in ('stage_wii_dol.ps1', 'run_wii_hardware.ps1',
                     'run_staged_wii_hardware.ps1', 'collect_staged_wii.ps1',
                     'validate_wii_pass.ps1'):
            text = (ROOT / 'tools' / name).read_text(encoding='utf-8')
            self.assertIn('"split_menus_perf_5m"', text, name)
        stage = (ROOT / 'tools/stage_wii_dol.ps1').read_text(encoding='utf-8')
        self.assertIn('"split_menus_perf_5m" { 300 }', stage)
        validate = (ROOT / 'tools/validate_wii_pass.ps1').read_text(encoding='utf-8')
        self.assertIn('"split_menus_perf_5m" { return %d }'
                      % srv.PROFILES[smp.PROFILE]['min_hb'], validate)
        self.assertIn('$pass.split_menus_perf.windows).Count -ne 12', validate)


if __name__ == '__main__':
    unittest.main()
