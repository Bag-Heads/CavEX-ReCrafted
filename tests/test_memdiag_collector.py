"""C15 rows are journaled with ordinary diagnostic identity, never graded."""
import importlib.util
import json
from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
source = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / 'tools/wii_telemetry_server.py'
spec = importlib.util.spec_from_file_location('memdiag_collector', source)
m = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = m
spec.loader.exec_module(m)

with tempfile.TemporaryDirectory() as td:
    c = m.Collector(m._selftest_args(Path(td), 'c15', 'far_walk_6m', expected_build='build4'))
    try:
        for kind in ('memdiag_pool', 'carve_extents'):
            if kind == 'memdiag_pool':
                row = dict(event=kind, v=1, up_ms=1, slabs=1, segments=4, used=2,
                    reserved_bytes=2638848, overflow=0, carve_fail=0, event_seq=1,
                    events_lost=0, events_pending=0, shrinks=0, shrink_fail=0,
                    dl_lists=2, dl_bytes=1000, far_reserved=0, far_used=0, far_bytes=0,
                    far_overflow=0, view_reserved=0, sample_us=1, prior_emit_us_max=1,
                    occupancy=[2])
            else:
                row = dict(event=kind, v=1, up_ms=300001, trigger='reserve_fail',
                    requested_bytes=659712, tag=5, valid=True, free_bytes=1000000,
                    largest_bytes=1000, walk_us=10, skipped=3, extent_total=1,
                    extents=[[32, 1032, 2, 659752, 1, 8192]])
            row.update(run_id='c15', future_field={'ignored': True})
            c.process(row)
            state = c.sp8_diag.summary()['memdiag'][kind]
            assert state['records'] == 1 and state['last'] == row
            count = len(c.telemetry_path.read_text().splitlines())
            for stale in (dict(row, run_id='old'), {k: v for k, v in row.items() if k != 'run_id'}):
                c.process(stale)
            assert len(c.telemetry_path.read_text().splitlines()) == count
            c.process(dict(row, v=999))
            assert c.sp8_diag.summary()['memdiag'][kind]['malformed'] == 1
            assert c.hb_count == 0 and not c.done
            assert c.sp8_diag.summary()['graded'] is False
            print('PASS', kind, 'journal, identity, unknown fields, malformed ungraded')
    finally:
        pass

with tempfile.TemporaryDirectory() as td:
    c = m.Collector(m._selftest_args(Path(td), 'c20', 'far_walk_6m', expected_build='build4'))
    # A v2 with no identity must not even be journalled; v1 compatibility stays.
    for v, accepted in ((2, False), (1, True)):
        before = c.telemetry_path.read_text() if c.telemetry_path.exists() else ''
        c.process(dict(event='mem1_churn', v=v, up_ms=1))
        after = c.telemetry_path.read_text() if c.telemetry_path.exists() else ''
        assert (after != before) == accepted, (v, accepted)
    assert m.memdiag_neighbor_size_hint(659752) == 'column_segment_candidate'
    assert m.memdiag_neighbor_size_hint(8448*256+256+32) == 'overlay_pool_candidate'
    assert m.memdiag_neighbor_size_hint(10240+256+32) == 'far_buffer_candidate'
    assert m.memdiag_neighbor_size_hint(52000) == 'packed_mesh_candidate'
    assert m.memdiag_neighbor_size_hint(8192) == 'unknown'
    print('PASS v2 missing identity rejected, v1 retained, offline physical-size hints')

# C42: fixture lines exactly as the device formats them (test_hw_telemetry
# test_c42_rows golden strings) plus the emitter's run_id / diag counters.
C42_FIXTURE = [
    '{"event":"admit_diag","v":1,"up_ms":163000,"seq":3,"lost":0,"request_id":2,'
    '"respawn":false,"op":"reserve","actor":"host","from_dim":-1,"to_dim":0,"slot":1,'
    '"generation":7,"branch":"new","result":"no_mem1","reason":5,"ticket":0,'
    '"budget":"read","arena1_free_bytes":9437184,"held_mem1_bytes":2097152,'
    '"margin_bytes":4194304,"requested_bytes":4718592,"mem2_free_bytes":33554432,'
    '"held_mem2_bytes":1048576,"mem2_margin_bytes":2097152,"requested_mem2_bytes":1310720,'
    '"ctx":[1,1,4],"run_id":"c42","diag_skips":0,"diag_waits":0,"diag_no_client":0}',
    '{"event":"screen_diag","v":1,"up_ms":5000,"p0":"pause","p1":"none",'
    '"p0_prev":"ingame","modal":false,"exit_pending":true,"paused":false,'
    '"world_loaded":true,"switch_pending":false,"changes":4,"since_ms":61000,'
    '"run_id":"c42","diag_skips":0,"diag_waits":0,"diag_no_client":0}',
]
for profile in ('split_dims_6m', 'split_play_8m', 'far_walk_6m'):
    with tempfile.TemporaryDirectory() as td:
        c = m.Collector(m._selftest_args(Path(td), 'c42', profile, expected_build='build8'))
        for line in C42_FIXTURE:
            row = json.loads(line)
            c.process(row)
        journal = [json.loads(x) for x in c.telemetry_path.read_text().splitlines()]
        kinds = [r.get('event') for r in journal]
        assert kinds.count('admit_diag') == 1 and kinds.count('screen_diag') == 1, kinds
        assert journal[kinds.index('admit_diag')]['arena1_free_bytes'] == 9437184
        assert c.hb_count == 0 and not c.done, profile
        assert c.sp8_diag.summary()['graded'] is False
        assert getattr(c, 'fail_reason', None) is None, (profile, c.fail_reason)
        if profile == 'split_dims_6m':
            print('PASS C42 admit_diag/screen_diag journaled ungraded under', profile)
            continue  # a stale row FAILS split_dims_6m (existing rule), not tested here
        # Stale identity is still rejected like every other row.
        before = len(journal)
        c.process(dict(json.loads(C42_FIXTURE[0]), run_id='old'))
        assert len(c.telemetry_path.read_text().splitlines()) == before
        print('PASS C42 admit_diag/screen_diag journaled ungraded under', profile)

# RESPAWN-TIMING: the respawn_timing row is journaled, diagnostic only.
RT_ROW = ('{"event":"respawn_timing","v":1,"owner":1,"press_to_ready_ms":3500,'
          '"press_to_ready_frames":105,"press_to_alive_ms":3600,'
          '"press_to_alive_frames":108,"run_id":"rt"}')
for profile in ('split_play_8m', 'far_walk_6m'):
    with tempfile.TemporaryDirectory() as td:
        c = m.Collector(m._selftest_args(Path(td), 'rt', profile, expected_build='build8'))
        c.process(json.loads(RT_ROW))
        journal = [json.loads(x) for x in c.telemetry_path.read_text().splitlines()]
        kinds = [r.get('event') for r in journal]
        assert kinds.count('respawn_timing') == 1, kinds
        assert journal[kinds.index('respawn_timing')]['press_to_alive_frames'] == 108
        assert c.hb_count == 0 and not c.done, profile
        assert getattr(c, 'fail_reason', None) is None, (profile, c.fail_reason)
        print('PASS RESPAWN-TIMING respawn_timing journaled ungraded under', profile)

# C44 MEM2OWNER: owner fields are journaled and summarised, never graded; a
# malformed owner block is counted without discarding the pre-C44 row.
with tempfile.TemporaryDirectory() as td:
    c = m.Collector(m._selftest_args(Path(td), 'c44', 'split_play_8m', expected_build='build8'))
    base = dict(event='carve_extents', v=1, up_ms=300001, trigger='reserve_fail',
        requested_bytes=69316, tag=1, valid=True, free_bytes=4392184,
        largest_bytes=68160, walk_us=10, skipped=0, extent_total=2,
        extents=[[64, 68200, 1, 4296, 1, 1160], [70000, 512, 0, 0, 2, 659752]], run_id='c44')
    row = dict(base, owners=[['list', 'untagged'], [None, 'pool_column']],
        req_tenant='list', omap=[4400, 4500, 0],
        live={'list': [4363, 10067264], 'untagged': [3, 9000]}, live_rest=[2, 10, 4000])
    c.process(row)
    state = c.sp8_diag.summary()['memdiag']['carve_extents']
    assert state['records'] == 1 and state['owners']['req_tenant'] == 'list'
    assert state['owners']['owners'][0] == {'offset': 64, 'bytes': 68200,
        'below': 'list', 'above': 'untagged'}
    assert state['first_reserve_fail_owners']['live']['list'] == [4363, 10067264]
    c.process(dict(row, trigger='low_water', req_tenant=None, up_ms=400000))
    state = c.sp8_diag.summary()['memdiag']['carve_extents']
    assert state['owners']['req_tenant'] is None
    assert state['first_reserve_fail_owners']['req_tenant'] == 'list'
    c.process(dict(row, owners=[['made_up', None], [None, None]], up_ms=400001))
    state = c.sp8_diag.summary()['memdiag']['carve_extents']
    assert state['owner_malformed'] == 1 and state['records'] == 3 and state['malformed'] == 0
    c.process(dict(base, up_ms=400002))  # pre-C44 row: no owner fields at all
    state = c.sp8_diag.summary()['memdiag']['carve_extents']
    assert state['records'] == 4 and state['owner_malformed'] == 1
    assert c.hb_count == 0 and not c.done and c.sp8_diag.summary()['graded'] is False
    print('PASS C44 carve_extents owners: journaled, summarised, malformed counted, ungraded')
