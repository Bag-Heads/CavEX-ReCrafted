"""Recorded cumulative snapshots: bucket bounds, wrap, queue peaks and budgets."""
import contextlib
import csv
import importlib.util
import io
import hashlib
import json
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('analyse_mp_fill', ROOT / 'tools/analyse_mp_fill.py')
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)
FIXTURE = ROOT / 'tests/fixtures/mp_fill.ndjson'


class FillAnalysisTests(unittest.TestCase):
    def setUp(self):
        self.records = [json.loads(s) for s in FIXTURE.read_text().splitlines()]

    def test_main_uses_the_tested_mesh_frame_transaction(self):
        main = (ROOT / 'source/main.c').read_text(encoding='utf-8')
        body = main[main.index('int main(int argc, char** argv)'):]
        self.assertIn('chunk_mesher_frame(main_mesh_receive, main_mesh_dispatch, &mesh_frame);', body)
        arm = body[body.index('if(mp_fill_scheduling) {'):]
        self.assertIn('chunk_mesher_frame(main_mesh_receive, main_mesh_dispatch, &mesh_frame);', arm[:arm.index('if(draw_viewports) {')])
        self.assertIn('"experimental.mp_fill_scheduling_int", 0) == 1', body)
        # The callback must resolve payloads after receive, rather than carry
        # a snapshot through menu/reset consumers.
        dispatch = main[main.index('static void main_mesh_dispatch('):main.index('int main(int argc, char** argv)')]
        self.assertIn('clin_frame_worlds_begin(&build_fw, f->view_count)', dispatch)
        self.assertIn('clin_frame_build(', dispatch)

    def test_default_off_main_blocks_and_order_match_head(self):
        # HEAD d543d9df2: exact old executable blocks (indent/blank lines ignored).
        # This protects the actual main positions and paused-frame receive guard,
        # not merely a fixture-local dispatch/receive transaction.
        # GUEST-RESPAWN-STUCK (811e436c2) re-pinned the DISPATCH block once: inside
        # the per-world loop that sets the build focus, a local respawn that is
        # loading gets its own focus (client_session_respawn_build_focus ->
        # world_set_respawn_build_focus, then `continue`); when no local respawn
        # loads, the loop runs the very same world_set_build_focus call as
        # d543d9df2. Nothing else in the block changed (statement order, the
        # single clin_frame_build call, the far gate). The receive block and
        # every position check below are unchanged.
        main = (ROOT / 'source/main.c').read_text(encoding='utf-8')
        body = main[main.index('int main(int argc, char** argv)'):]
        def digest(text):
            return hashlib.sha256('\n'.join(line.strip() for line in text.splitlines() if line.strip()).encode()).hexdigest()
        start = body.index('if(!mp_fill_scheduling) {')
        end = body.index('\n\t\t}\n', start)
        dispatch = body[body.index('\n', start) + 1:end]
        self.assertEqual(digest(dispatch), '3b1a17496dcb5f96dde33c753fa683c7dcb714f0736bbaaf6008ec5fade85c90')
        screen = body.index('watchdog_phase_main(WDM_SCREEN_UPDATE);', end)
        flip = body.index('gfx_flip_buffers(', screen)
        completed = body.index('clin_frame_render_completed(', flip)
        draw = body.index('if(draw_viewports) {', completed)
        start = body.index('if(!mp_fill_scheduling) {', draw)
        end = body.index('\n\t\t\t}', start)
        receive = body[body.index('\n', start) + 1:end]
        self.assertEqual(digest(receive), 'd7b20b4039bdb2e925c9082417da22ae63b947e3c0fd762e1432faf97bf90533')
        self.assertLess(start, body.index('vec3 top_plane_color', draw))
        self.assertEqual(body.count('clin_frame_build('), 1)
        self.assertLess(body.index('clin_frame_build('), screen)
        self.assertLess(screen, flip)
        self.assertLess(flip, completed)
        self.assertLess(completed, draw)

    def test_fixture_bounds_and_wrap(self):
        stages, queues, tokens = mod.summarize(self.records)
        a, b = stages
        self.assertEqual((a['count'], a['p50_upper_us'], a['p95_upper_us']), (4, 1000, 4000))
        self.assertEqual((a['max_upper_us'], a['mean_us']), (3500, 1625))
        self.assertEqual((b['count'], b['p50_upper_us'], b['p95_upper_us']), (2, 2000, 4000))
        self.assertIsNone(b['mean_us'])  # cumulative max cannot prove sum had <1 wrap
        self.assertEqual(queues[0], dict(queue='retained', last=2, sampled_window_max=7, boot_max=21))
        self.assertEqual((tokens[0]['passes'], tokens[0]['used'], tokens[0]['exhausted']), (3, 13, 1))
        self.assertEqual(tokens[0]['tracking_dropped'], 1)
        self.assertEqual(tokens[0]['used_0'], 1)

    def test_invalid_and_incoherent_snapshots(self):
        self.records[-1]['stages']['arrival_draw'][3] += 1
        a = mod.summarize(self.records)[0][0]
        self.assertFalse(a['histogram_consistent'])
        self.assertIsNone(a['p95_upper_us'])
        self.records[-1]['up_ms'] = 0
        with self.assertRaisesRegex(ValueError, 'uptime'):
            mod.summarize(self.records)
        with self.assertRaises(ValueError):
            mod.summarize(self.records[:1])

    def test_cli_fixture_csv(self):
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(mod.main([str(FIXTURE), '--out-dir', d]), 0)
            self.assertIn('boot-cumulative bounds', out.getvalue())
            for name in ('stages', 'queues', 'tokens'):
                with (Path(d) / (name + '.csv')).open(newline='') as f:
                    rows = list(csv.DictReader(f))
                    self.assertEqual({r['window'] for r in rows}, {'selected', 'interval'})
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                mod.main([str(FIXTURE), '--out-dir', d, '--start-ms', '2000'])

    def test_keyed_waits_wrap_unfinished_and_epoch(self):
        def event(stage, stamp, y=-1, reason='none', epoch=1):
            return dict(event='mp_chunk', v=1, run_id='r', build_id='b',
                        profile='p', k=[2, epoch, 7, -3, y, 9, 0 if y == -1 else 1], t=stamp,
                        g=4, s=stage, r=reason, drop=3)
        rows = [event('first_byte', mod.MOD - 100), event('last_byte', mod.MOD - 50),
                event('decode_event', mod.MOD - 40), event('retained', mod.MOD - 30,
                    reason='promotion_serial'), event('promote', 100),
                event('inflated', 120), event('install', 130, 0),
                event('authoritative_light', 130, 0),
                event('wait', 130, 0, 'scheduler_unvisited'),
                event('wait', 180, 0, 'worker_token'), event('mesh_admit', 230, 0),
                event('mesh_accept', 260, 0), event('visible', 270, 0),
                event('draw', 280, 0), event('install', 500, 0, epoch=2),
                event('wait', 500, 0, 'scheduler_unvisited', epoch=2)]
        waits, reasons = mod.chunk_tables(rows)
        found = {(r['epoch'], r['stage']): r for r in waits}
        self.assertEqual(found[1, 'first_byte->draw']['wait_us'], 380)
        self.assertEqual(found[1, 'install->mesh_admit']['wait_us'], 100)
        self.assertEqual(found[1, 'inflated->install']['wait_us'], 10)
        self.assertIsNone(found[2, 'install->mesh_admit']['wait_us'])
        self.assertEqual([(r['reason'], r['wait_us']) for r in reasons],
                         [('promotion_serial', 130), ('scheduler_unvisited', 50),
                          ('worker_token', 50), ('scheduler_unvisited', None)])
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()) as out:
            capture = Path(d) / 'keyed.ndjson'
            capture.write_text('\n'.join(json.dumps(r) for r in rows))
            self.assertEqual(mod.main([str(capture), '--out-dir', d]), 0)
            self.assertIn('Trace drops (boot cumulative): 3', out.getvalue())
            self.assertTrue((Path(d) / 'refusals.csv').exists())


if __name__ == '__main__':
    unittest.main()
