"""HELD-MAP-3 Commit A: the collector journals map_stages rows ungraded
(identity enforced like every diagnostic row: the mailbox appends run_id),
and map_stages_report.py names the largest indivisible stage and tail."""
import importlib.util
import json
from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


m = load('map_stages_collector', ROOT / 'tools/wii_telemetry_server.py')
rep = load('map_stages_report', ROOT / 'tools/map_stages_report.py')

NAMES = ['terrain', 'terrain_light', 'load_disk', 'load_miss', 'populate', 'save',
         'light_drain', 'other']


def wire(seq, pop_max, tail, unended=0):
    """One row exactly as map_fill_stages_format writes it, plus the
    identity suffix the diagnostic mailbox appends on the way out."""
    stage = {n: [0, 0] for n in NAMES}
    stage.update(terrain=[2, 18000], terrain_light=[2, 4000], populate=[3, pop_max], other=[2, 300])
    return dict(event='map_stages', v=1, seq=seq, units=2, lost_stages=0, unended=unended,
                deadline_us=100000, stage=stage, unit_max_us=22156 + pop_max,
                before_max_us=77643, tail_max_us=tail, update_max_us=77643 + 22156 + tail,
                worst=dict(x=12, z=-5, dim=0, kind=0, before_us=77643, unit_us=22156,
                           tail_us=tail, update_us=77643 + 22156 + tail, lost=0,
                           stages=[['terrain', 18000], ['terrain_light', 4000], ['other', 156]]),
                run_id='c81a', diag_skips=0, diag_waits=3, diag_no_client=0)


with tempfile.TemporaryDirectory() as td:
    c = m.Collector(m._selftest_args(Path(td), 'c81a', 'far_walk_6m', expected_build='b21'))
    good = wire(0, 30000, 205)
    c.process(json.loads(json.dumps(good)))
    lines = c.telemetry_path.read_text().splitlines()
    assert any(json.loads(l).get('event') == 'map_stages' for l in lines)
    count = len(lines)
    c.process(dict(good, run_id='old'))
    assert len(c.telemetry_path.read_text().splitlines()) == count, 'stale run must be rejected'
    assert c.hb_count == 0 and not c.done and not c.fail_reason, c.fail_reason
    print('PASS collector: map_stages journaled, stale run rejected, ungraded')

with tempfile.TemporaryDirectory() as td:
    tape = Path(td) / 'telemetry.ndjson'
    rows = [wire(0, 30000, 205), wire(1, 41000, 900, unended=1), wire(3, 12000, 100)]
    tape.write_text('\n'.join(json.dumps(r) for r in rows) + '\nnot json\n', encoding='utf-8')
    s = rep.summarize(rep.load(td))
    assert s['rows'] == 3 and s['units'] == 6 and s['unended'] == 1 and s['seq_gaps'] == 1, s
    assert s['largest_stage'] == 'populate' and s['largest_stage_us'] == 41000, s
    assert s['tail_max_us'] == 900 and s['fits_after_us'] == 100000 - 41000 - 900, s
    assert s['stage_n']['populate'] == 9 and s['worst']['tail_us'] == 900, s
    assert rep.main(['x', str(tape)]) == 0 and rep.main(['x']) == 2
    print('PASS report: largest indivisible stage, largest tail, seq gaps, unended')
