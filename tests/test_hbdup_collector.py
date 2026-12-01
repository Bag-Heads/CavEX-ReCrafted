"""HBDUP: exact D5 terminal wire through the live TCP receive loop, offline.
The original profile_done tail is truncated: never synthesize its missing bytes.
"""
import argparse
import importlib.util
import json
from pathlib import Path
import sys
import tempfile
import shutil
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))

# Verbatim D5 lines, LF separators only.
RAW_HEARTBEATS = b'{"event":"heartbeat","run_id":"b16_sp8k_s1204","profile":"split_play_8m","build_id":"f4a833a_11.09","up_ms":847591339030,"tick":377,"wf":59.94,"gpu_ms":10.48,"vsync_ms":0.64,"ms_bfs":0.46,"ms_light":0.00,"ms_lod":0.23,"ms_build":0.18,"ms_recv":0.00,"ms_render":0.79,"ms_tick":0.00,"ms_bfs_max":30.39,"ms_light_max":10.68,"ms_lod_max":22.59,"ms_build_max":25.35,"chunks":165,"mesh_q":0,"mesh_stale":178,"mesh_trunc":0,"estk":0,"near_evict_defer":2,"srv_rt_us":1839,"srv_wt_us":437,"heap_used_kb":7485,"heap_free_kb":312,"hblk":1339,"htop_kb":97,"mem1_free_kb":5700,"m1k":[1423,33,0,1,13,0],"mem2_free_kb":1371,"spill":4,"oom":0,"dlbad":0,"dlcall":0,"wpad":-1,"wksp":146224,"wkspT":262128,"wkspU":115912,"wkspB":1,"x":38.55,"y":86.60,"z":198.07,"rx_deg":-5.74,"ry_deg":115.78,"near_radius":2,"far_view_distance":6,"fring":0,"far_missing":0,"far_missing_max":0,"far_settle_ms":0,"srv_gen_us":0,"srv_gen_cols":0,"srv_gen_backlog":0,"srv_loop_it":20,"srv_elapsed_ms":5,"srv_ticks_pend":0,"srv_partial_m":239,"srv_sleep_ms":39,"srv_far_us_max":0,"cw_set_n":0,"lw_to_admits":0,"cflood":691,"ndisp":221,"lq":[1,0,2,0,1,0,2,0,0,0,2,0,190,0,205,0,0,0,190,0,0,0,0,0,0,0],"lqd_v":3,"lqd":[0,0,0,0,0,0,0,0,0,0,0,0,3,0,2001,2139,0,0,0,0,0,0],"wd_main":20,"wd_srv":13,"wd_worker":1,"wd_hb_gap_max_ms":250,"world_loaded":true,"map_step":0,"map_max":0,"np_entered":0,"np_skipped":0,"np_focus":0,"np_flags":0,"np_rows":0,"map_sign":false,"smig_state":0,"smig_ms":0,"smig_regions":0,"smig_chunks":0,"smig_signs":0,"smig_expected":0,"smig_verified":0,"smig_chests":0,"smig_chests_expected":0,"smig_chests_verified":0,"smig_spawners":0,"smig_spawners_expected":0,"smig_spawners_verified":0,"save_fail_n":0,"save_fail_stage":0,"save_fail_sub":0,"save_skip_n":4,"save_idx_fb":0,"mp_state":0,"mp_gen":0,"mp_login":0,"mp_ret_kb":0,"mp_ret_n":0,"mp_ready":0,"mp_backlog":0,"mp_evt_q":0,"mp_evict":0,"mp_alloc_fail":0,"mp_reconn":0,"wl_pending":0,"wl_failed":0,"mp_rx_kb":0,"mp_end":0,"mp_end_phase":0,"mp_end_rx":0,"mp_end_reason":"","mp_dec_phase":0,"mp_dec_pkt":0,"mp_dec_have":0,"mp_dec_need":0,"mp_move_ticks":0,"mp_move_samples":0,"rpcdrop":0,"mp_adm_radius":0,"mp_resident_cols":0,"mp_backed_cols":0,"mp_backing_kb":0,"mp_backing_peak_kb":0,"mp_demotions":0,"mp_compactions":0,"mp_backing_refusals":0,"mp_ready_pending":0,"music_key":0,"music_ms":0,"music_underruns":0,"music_starts":0,"music_rejects":0,"music_dur":0,"mrs_cycles":0,"mrs_target":0,"mrs_wedge":false,"creative":false,"dlcalls":858,"tris":122440,"ms_mesh_worker":6.08,"ms_mesh_worker_max":278.44,"mem2_lock_wait":96,"tel_fail":0,"tel_last_errno":0,"tel_quiesced":false,"frame_counter":22162,"mem2_carve_free_kb":3595,"chunks_meshed":20917,"near_missing":0,"near_mesh_pending":0,"near_missing_max":151,"near_settle_ms":14001,"edit_to_visible_frames":2403,"load_screen_ms":5121,"player_health":160,"loading_screen":false,"perf_frames":21247,"perf_max_us":66910,"perf_over_30ms":151,"perf_gpu_over_16600":197,"perf_gpu_over_8000":10328,"perf_invalid":0,"perf_duration_us":360970188,"far_storage":0,"vi_ready_max_us":46470,"vi_ready_over_8000":19,"gpu_poll_late_max_us":45784,"gpu_poll_late_over_8000":792,"server_time":7417,"sd_trace_max_us":0,"sd_trace_over_30ms":0,"tel_drop":8,"tel_it":107,"tel_sends":5,"tel_smax_us":6590,"tel_qmax":5,"tel_hb_repl":0,"tel_wto":0,"tel_stg":0,"tel_stg_us":2000,"tel_pmax_us":249,"tel_xmax_us":2437,"tel_abd":0,"tel_pret":1,"tel_prev":8,"tel_sret":1,"srv_us":[322494,25975503,23091850,5302591,1270623,19717226,2198,1606899,45487,7632,3187233],"guard_scan_us":[2635,658],"world_us":[18536791,491036,878401,0,0,0,16346315,577256,12321134,4247467,15622771,8821797,3844792,0],"worst_parts_us":[2210,3,10896,546,2,218,1307,45269,2,2332,19,14325,3,42,99,5,2239,0,46,12],"split_live":1,"split_pending":0,"split_toggle_ms":0,"split_last_ok":-1,"d1":[1,0,0,0,0],"tnt_valid":1,"tnt_st":0,"tnt_bits":0,"tnt_primed_left":0,"tnt_carved":0,"tnt_pad":0,"tnt_gen":2,"tnt_tick":0,"blc":[0,9,9,262,262,1,4192],"rzv":2,"rzt":9212,"rzf":0,"rza":[[0,1,2,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,7700],[0,1,2,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,5905]],"rze":[[0,0,0,0,0,0,0,0],[0,0,0,0,0,0,0,0]],"anchor_sep":0,"anchor_ready":true,"anchor_measuring":true,"anchor_ms":360008,"anchor_collision":false,"anchor_near_owed":[0,0],"anchor_oldest":[0,0],"anchor_missing":[0,0],"anchor_mesh_pending":[0,0],"anchor_far_missing":[0,0],"anchor_far_max":[0,0],"anchor_far_mesh_pending":[0,0],"anchor_ready_streak":3,"anchor_load_faults":[0,0,0],"anchor_run_faults":[0,4,0],"anchor_deaths":0,"anchor_walk":[7200,0,0,0,1],"actual_tps":19.981,"tick_backlog":1,"anchor_load_carve_min":2742,"anchor_run_carve_min":2209,"anchor_frame_total":21190,"anchor_frame_dropped":0,"anchor_frame_us":[16736,17001,16329,16693,17000,16325,16708,17024,16324,16688,17033,16327,16708,17018,16332,16689,17019,16338,16681,17023,16324,16706,17011,16323,16697,17002,16397,16657,16988,16338,16700,16998,16340,16707,17023,16321,16691,17057,16332,16690,17013,16338,16700,16991,16345,16693,17027,16347,16703,17009,16341,16695,17034,16321,16681,17037,16309,16698,17060,16337],"anchor_death_cause":"none","anchor_damage_cause":"unknown","act0":[0,0,0,0,0,0],"act1":[0,0,0,0,0,0],"act_health":[160,96],"cpv":3,"column_pool_used":162,"column_pool_peak":171,"column_pool_slabs":6,"column_pool_overflow":0,"column_pool_carve_fail":0,"budget_valid":true,"budget_wii":true,"budget_resident":162,"budget_live_backings":162,"budget_reserved":0,"budget_prepeak":0,"budget_peak":175,"budget_waits":0,"budget_phase":2,"cps":[32,32,32,32,29,5],"dll":4439,"dlb":9868800,"cpe":[2,0,0,0],"dlo":[9868800,4439,0,0,0,0,0,0,86048,2140224,7642528,0],"pac":[0,0,0,0,0,0,0,0,0],"g9p_v":1,"g9p":[1,1000,1,8,11824556,78388,11746168,0,74337,0,0,4051,4051,4066639,1534,0,0,101,495,38,315,3102],"item_nbt_exhaustions":0,"op":1545,"oph":1577,"opc":8448,"opf":0,"oer":0,"orc":0,"ocy":0,"oex":0,"owu":0,"db":162,"ds":162,"dln":4439,"dls":0,"dlp":0,"dlbp":11356,"dlbo":0,"dlbf":0,"dlbm":3,"dlbs":0,"dlbc":168936,"dlbx":0,"srv_ph":[0,2559,0,43710,20787,40,40,4833,0,0,0,0,1572,924580,0,0,0,0,0,427,0,1749,484,0],"tclk":[40,1001,20,0,0,0,830,915,20,20,1,366,0,0],"gx":-43.3,"gy":72.04,"gz":19.3,"guest_head_block":0,"guest_air":300,"split_reach":4,"server_radius":4,"mem2_carve_largest_valid":true,"mem2_carve_largest_allocatable_bytes":265376}\n{"event":"heartbeat","run_id":"b16_sp8k_s1204","profile":"split_play_8m","build_id":"f4a833a_11.09","up_ms":847591339034,"tick":378,"wf":0.00,"gpu_ms":10.48,"vsync_ms":0.64,"ms_bfs":0.46,"ms_light":0.00,"ms_lod":0.23,"ms_build":0.18,"ms_recv":0.00,"ms_render":0.79,"ms_tick":0.00,"ms_bfs_max":30.39,"ms_light_max":10.68,"ms_lod_max":22.59,"ms_build_max":25.35,"chunks":165,"mesh_q":0,"mesh_stale":178,"mesh_trunc":0,"estk":0,"near_evict_defer":2,"srv_rt_us":1839,"srv_wt_us":437,"heap_used_kb":7485,"heap_free_kb":312,"hblk":1339,"htop_kb":97,"mem1_free_kb":5700,"m1k":[1423,33,0,1,13,0],"mem2_free_kb":1371,"spill":4,"oom":0,"dlbad":0,"dlcall":0,"wpad":-1,"wksp":146120,"wkspT":262128,"wkspU":116016,"wkspB":1,"x":38.55,"y":86.60,"z":198.07,"rx_deg":-5.74,"ry_deg":115.78,"near_radius":2,"far_view_distance":6,"fring":0,"far_missing":0,"far_missing_max":0,"far_settle_ms":0,"srv_gen_us":0,"srv_gen_cols":0,"srv_gen_backlog":0,"srv_loop_it":20,"srv_elapsed_ms":5,"srv_ticks_pend":0,"srv_partial_m":239,"srv_sleep_ms":39,"srv_far_us_max":0,"cw_set_n":0,"lw_to_admits":0,"cflood":691,"ndisp":221,"lq":[1,0,2,0,1,0,2,0,0,0,2,0,190,0,205,0,0,0,190,0,0,0,0,0,0,0],"lqd_v":3,"lqd":[0,0,0,0,0,0,0,0,0,0,0,0,3,0,0,0,0,0,0,0,0,0],"wd_main":20,"wd_srv":13,"wd_worker":1,"wd_hb_gap_max_ms":250,"world_loaded":true,"map_step":0,"map_max":0,"np_entered":0,"np_skipped":0,"np_focus":0,"np_flags":0,"np_rows":0,"map_sign":false,"smig_state":0,"smig_ms":0,"smig_regions":0,"smig_chunks":0,"smig_signs":0,"smig_expected":0,"smig_verified":0,"smig_chests":0,"smig_chests_expected":0,"smig_chests_verified":0,"smig_spawners":0,"smig_spawners_expected":0,"smig_spawners_verified":0,"save_fail_n":0,"save_fail_stage":0,"save_fail_sub":0,"save_skip_n":4,"save_idx_fb":0,"mp_state":0,"mp_gen":0,"mp_login":0,"mp_ret_kb":0,"mp_ret_n":0,"mp_ready":0,"mp_backlog":0,"mp_evt_q":0,"mp_evict":0,"mp_alloc_fail":0,"mp_reconn":0,"wl_pending":0,"wl_failed":0,"mp_rx_kb":0,"mp_end":0,"mp_end_phase":0,"mp_end_rx":0,"mp_end_reason":"","mp_dec_phase":0,"mp_dec_pkt":0,"mp_dec_have":0,"mp_dec_need":0,"mp_move_ticks":0,"mp_move_samples":0,"rpcdrop":0,"mp_adm_radius":0,"mp_resident_cols":0,"mp_backed_cols":0,"mp_backing_kb":0,"mp_backing_peak_kb":0,"mp_demotions":0,"mp_compactions":0,"mp_backing_refusals":0,"mp_ready_pending":0,"music_key":0,"music_ms":0,"music_underruns":0,"music_starts":0,"music_rejects":0,"music_dur":0,"mrs_cycles":0,"mrs_target":0,"mrs_wedge":false,"creative":false,"dlcalls":858,"tris":122440,"ms_mesh_worker":6.08,"ms_mesh_worker_max":278.44,"mem2_lock_wait":96,"tel_fail":0,"tel_last_errno":0,"tel_quiesced":false,"frame_counter":22162,"mem2_carve_free_kb":3595,"chunks_meshed":20917,"near_missing":0,"near_mesh_pending":0,"near_missing_max":151,"near_settle_ms":14001,"edit_to_visible_frames":2403,"load_screen_ms":5121,"player_health":160,"loading_screen":false,"perf_frames":21247,"perf_max_us":66910,"perf_over_30ms":151,"perf_gpu_over_16600":197,"perf_gpu_over_8000":10328,"perf_invalid":0,"perf_duration_us":360970188,"far_storage":0,"vi_ready_max_us":46470,"vi_ready_over_8000":19,"gpu_poll_late_max_us":45784,"gpu_poll_late_over_8000":792,"server_time":7417,"sd_trace_max_us":0,"sd_trace_over_30ms":0,"tel_drop":8,"tel_it":4,"tel_sends":3,"tel_smax_us":1523,"tel_qmax":5,"tel_hb_repl":0,"tel_wto":0,"tel_stg":1,"tel_stg_us":0,"tel_pmax_us":235,"tel_xmax_us":823,"tel_abd":0,"tel_pret":1,"tel_prev":8,"tel_sret":1,"srv_us":[322494,25975503,23091850,5302591,1270623,19717226,2198,1606899,45487,7632,3187233],"guard_scan_us":[2635,658],"world_us":[18536791,491036,878401,0,0,0,16346315,577256,12321134,4247467,15622771,8821797,3844792,0],"worst_parts_us":[2210,3,10896,546,2,218,1307,45269,2,2332,19,14325,3,42,99,5,2239,0,46,12],"split_live":1,"split_pending":0,"split_toggle_ms":0,"split_last_ok":-1,"d1":[1,0,0,0,0],"tnt_valid":1,"tnt_st":0,"tnt_bits":0,"tnt_primed_left":0,"tnt_carved":0,"tnt_pad":0,"tnt_gen":2,"tnt_tick":0,"blc":[0,9,9,262,262,2,4192],"rzv":2,"rzt":9212,"rzf":0,"rza":[[0,1,2,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,7700],[0,1,2,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,5905]],"rze":[[0,0,0,0,0,0,0,0],[0,0,0,0,0,0,0,0]],"anchor_sep":0,"anchor_ready":true,"anchor_measuring":true,"anchor_ms":360008,"anchor_collision":false,"anchor_near_owed":[0,0],"anchor_oldest":[0,0],"anchor_missing":[0,0],"anchor_mesh_pending":[0,0],"anchor_far_missing":[0,0],"anchor_far_max":[0,0],"anchor_far_mesh_pending":[0,0],"anchor_ready_streak":3,"anchor_load_faults":[0,0,0],"anchor_run_faults":[0,4,0],"anchor_deaths":0,"anchor_walk":[7200,0,0,0,1],"actual_tps":0.000,"tick_backlog":1,"anchor_load_carve_min":2742,"anchor_run_carve_min":2209,"anchor_frame_total":21190,"anchor_frame_dropped":0,"anchor_frame_us":[],"anchor_death_cause":"none","anchor_damage_cause":"unknown","act0":[0,0,0,0,0,0],"act1":[0,0,0,0,0,0],"act_health":[160,96],"cpv":3,"column_pool_used":162,"column_pool_peak":171,"column_pool_slabs":6,"column_pool_overflow":0,"column_pool_carve_fail":0,"budget_valid":true,"budget_wii":true,"budget_resident":162,"budget_live_backings":162,"budget_reserved":0,"budget_prepeak":0,"budget_peak":175,"budget_waits":0,"budget_phase":2,"cps":[32,32,32,32,29,5],"dll":4439,"dlb":9868800,"cpe":[2,0,0,0],"dlo":[9868800,4439,0,0,0,0,0,0,86048,2140224,7642528,0],"pac":[0,0,0,0,0,0,0,0,0],"g9p_v":1,"g9p":[1,1000,1,8,11824556,78388,11746168,0,74337,0,0,4051,4051,4066639,1534,0,0,101,495,38,315,3102],"item_nbt_exhaustions":0,"op":1545,"oph":1577,"opc":8448,"opf":0,"oer":0,"orc":0,"ocy":0,"oex":0,"owu":0,"db":162,"ds":162,"dln":4439,"dls":0,"dlp":0,"dlbp":11356,"dlbo":0,"dlbf":0,"dlbm":3,"dlbs":0,"dlbc":168936,"dlbx":0,"tclk":[40,1001,20,0,0,0,830,915,20,20,1,366,0,0],"gx":-43.3,"gy":72.04,"gz":19.3,"guest_head_block":0,"guest_air":300,"split_reach":4,"server_radius":4,"mem2_carve_largest_valid":true,"mem2_carve_largest_allocatable_bytes":265376}\n'
RAW_TAIL = b'{"event":"mem2_census","run_id":"b16_sp8k_s1204","profile":"split_play_8m","build_id":"f4a833a_11.09","up_ms":847591339034,"mem2_refusals":0,"mem2_refusal_classes":{"buffer_pool_acquire":0,"buffer_reserve":0,"buffer_clone_exact":0,"codec_alloc":0,"codec_take":0,"__compress":0,"__decompress":0,"retain_raw":0,"stack_client_grow":0,"stack_reserve_mem2":0,"stack_reserve":0,"server_world_light_grow":0,"hw_chunk_cost_enable":0,"other":0}}\n{"event":"profile_done","run_id":"b16_sp8k_s1204","profile":"split_play_8m","status":"ok","completion_deferred":0,"completion_refused":0'


def replay(m, raw, label):
    class BufferedSocket:
        def __init__(self):
            # Put the final 2 KiB of the last heartbeat and the whole tail
            # in ONE recv (<=4096), including when the heartbeat spans reads.
            last = raw.rfind(b'{"event":"heartbeat"')
            end = raw.index(b'\n', last) + 1
            cut = max(last, end - 2048)
            self.chunks = iter((raw[:cut], raw[cut:]))
            self.pending = b''
            self.calls = 0
        def __enter__(self): return self
        def __exit__(self, *args): pass
        def settimeout(self, seconds): pass
        def recv(self, size):
            self.calls += 1
            if not self.pending:
                self.pending = next(self.chunks, b'')
            result, self.pending = self.pending[:size], self.pending[size:]
            return result

    sock = BufferedSocket()
    with tempfile.TemporaryDirectory(prefix='hbdup_') as td:
        out = Path(td)
        args = m._selftest_args(out, 'b16_sp8k_s1204', 'split_play_8m',
            expected_build='f4a833a_11.09', duration=480,
            connect_timeout=1, tcp_connect_host='offline-double', tcp_connect_port=1)
        with patch.object(m.socket, 'create_connection', return_value=sock), \
             patch.object(m.time, 'monotonic', return_value=100.0):
            rc = m.run_tcp_pull(args)
        report = json.loads((out / ('FAIL.json' if rc else 'PASS.json')).read_text())
        journal = [json.loads(line) for line in (out / 'telemetry.ndjson').read_text().splitlines()]
        wire = (out / 'telemetry-wire.bin').read_bytes()
        print(label, 'verdict=', report['status'], report.get('failure_class'),
              'journal=', [x['event'] for x in journal], flush=True)
        return report, journal, wire


COLLECTOR = ROOT / 'tools/wii_telemetry_server.py'


def load_collector(source):
    spec = importlib.util.spec_from_file_location('hbdup_collector', source)
    m = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = m
    spec.loader.exec_module(m)
    return m


class ResampleTests(unittest.TestCase):
    def setUp(self):
        self.m = load_collector(COLLECTOR)
        self.beats = RAW_HEARTBEATS.splitlines(keepends=True)
        self.census, self.done = RAW_TAIL.splitlines()

    def test_exact_fixture_provenance(self):
        merge = ROOT.parent / 'merge'
        if not (merge / 'D5-terminal-heartbeats.ndjson').exists():
            self.skipTest('external D5 evidence unavailable; embedded exact bytes remain')
        self.assertEqual(RAW_HEARTBEATS, (merge / 'D5-terminal-heartbeats.ndjson').read_bytes())
        self.assertEqual(RAW_TAIL, (merge / 'D5-wire-terminal-tail.ndjson').read_bytes())

    def test_exact_d5_truncated_tail(self):
        report, journal, wire = replay(self.m, RAW_HEARTBEATS + RAW_TAIL, 'EXACT D5 truncated done')
        self.assertNotEqual(report.get('failure_class'), 'guest_progress_invalid')
        self.assertEqual(report['same_frame_resamples'], 1)
        self.assertIn(self.census, wire)
        self.assertIn(json.loads(self.census), journal)
        self.assertFalse(any(x['event'] == 'profile_done' for x in journal))
        # Missing closing brace/newline is real; never fabricate receipt.
        self.assertEqual(report['failure_class'], 'socket_closed_after_heartbeat')

    def test_complete_tail_processed(self):
        complete = self.done + b'}\n'  # explicitly synthetic completion
        report, journal, _ = replay(self.m, RAW_HEARTBEATS + self.census + b'\n' + complete,
                                     'SYNTHETIC complete D5 tail')
        self.assertNotEqual(report.get('failure_class'), 'guest_progress_invalid')
        self.assertEqual(report['same_frame_resamples'], 1)
        self.assertIn(json.loads(self.census), journal)
        self.assertIn(json.loads(complete), journal)

    def test_strict_clocks(self):
        for name, changes in (
            ('equal anchor distinct frame', dict(frame_counter=22163)),
            ('backward anchor', dict(anchor_ms=360007)),
            ('backward uptime resample', dict(up_ms=847591339029)),
            ('backward uptime distinct frame', dict(up_ms=847591339029, frame_counter=22163, anchor_ms=360009)),
        ):
            with self.subTest(case=name):
                later = dict(json.loads(self.beats[1]), **changes)
                report, _, _ = replay(self.m, self.beats[0] + json.dumps(later).encode() + b'\n', name)
                self.assertEqual(report['failure_class'], 'guest_progress_invalid')
                self.assertEqual(report['same_frame_resamples'], 0)

    def test_resample_does_not_change_progress_window(self):
        with tempfile.TemporaryDirectory() as td:
            c = self.m.Collector(self.m._selftest_args(Path(td), 'b16_sp8k_s1204',
                'split_play_8m', expected_build='f4a833a_11.09'))
            first, second = map(json.loads, self.beats)
            self.m.ingest_telemetry_line(c, json.dumps(first))
            before = (list(c.guest_progress), c.guest_total_distance_walked,
                      c.min_window_displacement, c.guest_stall_window)
            # Equal uptime also qualifies. Coordinates are not a new progress sample.
            second.update(up_ms=first['up_ms'], gx=99999, gz=99999)
            self.m.ingest_telemetry_line(c, json.dumps(second))
            self.assertFalse(c.done)
            self.assertEqual(c.same_frame_resamples, 1)
            self.assertEqual(before, (list(c.guest_progress), c.guest_total_distance_walked,
                                     c.min_window_displacement, c.guest_stall_window))
            # Third sample must compare uptime against the immediate resample.
            second.update(up_ms=first['up_ms'] - 1, tick=379)
            self.m.ingest_telemetry_line(c, json.dumps(second))
            self.assertEqual(c.failure_class, 'guest_progress_invalid')

    def test_two_consecutive_resamples_fail(self):
        first, second = map(json.loads, self.beats)
        third = dict(second, up_ms=second['up_ms'] + 1, tick=second['tick'] + 1)
        raw = b''.join(json.dumps(beat).encode() + b'\n'
                       for beat in (first, second, third))
        report, _, _ = replay(self.m, raw, 'second consecutive resample')
        self.assertEqual(report['status'], 'FAIL')
        self.assertEqual(report['failure_class'], 'guest_progress_invalid')
        self.assertEqual(report['reason'], 'more than one same-frame resample')
        self.assertEqual(report['same_frame_resamples'], 1)

    def test_new_frame_resets_resample_limit(self):
        with tempfile.TemporaryDirectory() as td:
            c = self.m.Collector(self.m._selftest_args(Path(td), 'b16_sp8k_s1204',
                'split_play_8m', expected_build='f4a833a_11.09'))
            first, second = map(json.loads, self.beats)
            third = dict(first, frame_counter=22163, anchor_ms=360009,
                         up_ms=second['up_ms'] + 1, tick=379)
            fourth = dict(third, up_ms=third['up_ms'] + 1, tick=380)
            for beat in (first, second, third, fourth):
                self.m.ingest_telemetry_line(c, json.dumps(beat))
            self.assertFalse(c.done)
            self.assertIsNone(c.failure_class)
            self.assertEqual(c.same_frame_resamples, 2)
            self.assertEqual(len(c.guest_progress), 2)

    def test_distinct_frame_tick_compares_to_resample(self):
        with tempfile.TemporaryDirectory() as td:
            c = self.m.Collector(self.m._selftest_args(Path(td), 'b16_sp8k_s1204',
                'split_play_8m', expected_build='f4a833a_11.09'))
            first, second = map(json.loads, self.beats)
            second['tick'] += 1
            for beat in (first, second):
                self.m.ingest_telemetry_line(c, json.dumps(beat))
            third = dict(second, frame_counter=22163, anchor_ms=360009, tick=378)
            self.m.ingest_telemetry_line(c, json.dumps(third))
            self.assertEqual(c.failure_class, 'guest_progress_invalid')
            self.assertEqual(c.fail_reason, 'guest progress tick did not increase')

    def test_anchor_frames_rates_and_gap(self):
        a = self.m.AnchorEvidence('split_play_8m')
        first, second = map(json.loads, self.beats)
        # Seed the existing cumulative frame boundary (this is a tail fixture).
        a.last_total = first['anchor_frame_total'] - len(first['anchor_frame_us'])
        a.note(first)
        before = a.summary()
        a.note(second)
        after = a.summary()
        self.assertEqual(after['frames'], before['frames'])
        self.assertEqual(after['fps_p01'], before['fps_p01'])
        self.assertEqual(after['actual_tps'], before['actual_tps'])
        self.assertNotIn('missing per-frame samples', a.errors)
        self.assertIsNone(self.m.heartbeat_gap(first, second))

    def test_soak_zero_delta_is_safe(self):
        # Existing soak consumers: minute minima/slopes and a stationary route
        # are unchanged by another sample at the same uptime.
        judge = self.m.LeakJudge(660)
        beat = json.loads(self.beats[0])
        start = beat['up_ms']
        for seconds in range(661):
            judge.note(dict(beat, up_ms=start + seconds * 1000))
        before = judge.report()
        judge.note(dict(beat, up_ms=start + 660000))
        after = judge.report()
        self.assertEqual(before['errors'], after['errors'])
        self.assertEqual(before['pools'], after['pools'])
        distance = self.m.SoakDistance('perf_stress_5m', 660)
        route_beat = dict(beat, dim_v0=0, dim_v1=0)
        distance.note(route_beat)
        distance.note(route_beat)
        self.assertIsNone(distance.error)

    def test_drain_after_fail_keeps_first_verdict(self):
        later = dict(json.loads(self.beats[1]), frame_counter=22163)
        complete = json.loads(self.done + b'}')
        extra = dict(complete, status='failed:negative-control')
        raw = (self.beats[0] + json.dumps(later).encode() + b'\n' + self.census + b'\n'
               + json.dumps(complete).encode() + b'\n' + json.dumps(extra).encode() + b'\n')
        report, journal, _ = replay(self.m, raw, 'FAIL buffered drain')
        self.assertEqual(report['failure_class'], 'guest_progress_invalid')
        self.assertEqual(report['reason'], 'guest progress clock did not advance')
        self.assertIn(json.loads(self.census), journal)
        self.assertIn(complete, journal)
        self.assertIn(extra, journal)


def real_replays(base):
    m = load_collector(COLLECTOR)
    for name in ('b16_sp8k', 'b16_sp8', 'b16_ps'):
        src = base / name
        report_path = next(p for p in (src / 'FAIL.json', src / 'PASS.json') if p.exists())
        recorded = json.loads(report_path.read_text())
        original = (src / 'telemetry.ndjson').read_bytes()
        with tempfile.TemporaryDirectory(prefix='hbdup_real_') as td:
            copied = Path(td) / name
            copied.mkdir()
            shutil.copyfile(src / 'telemetry.ndjson', copied / 'telemetry.ndjson')
            shutil.copyfile(report_path, copied / report_path.name)
            args = m._selftest_args(Path(td) / 'unused', recorded['run_id'], recorded['profile'],
                expected_build=recorded['last_heartbeat']['build_id'], replay=str(copied),
                profile_override='', vehicle_pc_replay=False, vehicle_replay_out='',
                soak_minutes=recorded.get('soak_seconds', 0) // 60, soak_fly=False,
                duration=recorded.get('soak_seconds', 0))
            captured = []
            init = m.Collector.__init__
            def remember(self, *a, **kw):
                init(self, *a, **kw)
                captured.append(self)
            with patch.object(m.Collector, '__init__', remember):
                rc = m.replay_run_dir(args)
            c = captured[0]
            status = 'FAIL' if c.fail_reason else 'PASS'
            assert rc == (1 if status == 'FAIL' else 0), (name, rc, status)
            print('REAL REPLAY', name, status, 'failure_class=', c.failure_class,
                  'reason=', c.fail_reason or c.pass_reason,
                  'same_frame_resamples=', c.same_frame_resamples, flush=True)
            if name == 'b16_sp8k':
                assert status == 'FAIL' and c.failure_class != 'guest_progress_invalid'
                assert any('spill' in e for e in c.anchor.errors), c.anchor.errors
                assert any('2246' in e for e in c.anchor.errors), c.anchor.errors
            else:
                assert status == recorded['status'], (name, status, recorded['status'])
                assert c.failure_class == recorded.get('failure_class'), (name, c.failure_class, recorded.get('failure_class'))
        assert (src / 'telemetry.ndjson').read_bytes() == original
    print('PASS real replays 3/3; source telemetry unchanged')


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('--collector', type=Path, default=COLLECTOR)
    ap.add_argument('--real-runs', type=Path)
    args, rest = ap.parse_known_args()
    COLLECTOR = args.collector
    if args.real_runs:
        real_replays(args.real_runs)
    else:
        unittest.main(argv=[sys.argv[0]] + rest)
