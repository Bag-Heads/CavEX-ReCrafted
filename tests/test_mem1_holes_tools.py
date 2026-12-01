"""MEM1HOLES: the collector journals mem1_holes rows ungraded (identity
enforced like every diagnostic row), and the read-out names the neighbour
size whose pinned hole bytes grew, using the device's requested-size table."""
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


m = load('mem1_holes_collector', ROOT / 'tools/wii_telemetry_server.py')
rep = load('mem1_holes_report', ROOT / 'tools/mem1_holes_report.py')

SIZES = [3000, 300, 2000, 4096, 4228, 24]  # chunk_shell -> 3008-byte chunk


def row(up_ms, shell_pin_bytes, below_top_addr=0x805fffe0, valid=1):
    r = dict(event='mem1_holes', v=1, run_id='mh', profile='far_walk_6m',
             build_id='build4', up_ms=up_ms, valid=valid, walk_us=900,
             prior_emit_us_max=0, skipped=0, chunks=100, sizes=SIZES,
             owner_bytes=[1, 2, 3, 4])
    if valid:
        r.update(partial=0, used=[90, 6000000], free=[10, 300000 + shell_pin_bytes],
                 top=[0x80600000, 4096], below_top=[below_top_addr, 3008],
                 big=[[0x80500020, 65536, 3008, 3008]],
                 pin_above=[[3008, 5, shell_pin_bytes], [48, 2, 192]],
                 pin_above_other=[0, 0],
                 pin_below=[[32, 1, 64]], pin_below_other=[0, 0])
    return r


with tempfile.TemporaryDirectory() as td:
    c = m.Collector(m._selftest_args(Path(td), 'mh', 'far_walk_6m', expected_build='build4'))
    good = row(60000, 1000)
    c.process(dict(good, future_field=1))
    lines = c.telemetry_path.read_text().splitlines()
    assert any(json.loads(l).get('event') == 'mem1_holes' for l in lines)
    count = len(lines)
    c.process(dict(good, run_id='old'))
    assert len(c.telemetry_path.read_text().splitlines()) == count
    assert c.hb_count == 0 and not c.done and not c.fail_reason
    print('PASS collector: mem1_holes journaled, stale run rejected, ungraded')

with tempfile.TemporaryDirectory() as td:
    tape = Path(td) / 'telemetry.ndjson'
    rows = [row(60000 * k, 1000 + 50000 * k, 0x805fffe0 + (k // 3) * 8) for k in range(1, 7)]
    rows.insert(2, row(150000, 0, valid=0))
    tape.write_text('\n'.join(json.dumps(r) for r in rows) + '\nnot json\n', encoding='utf-8')
    s = rep.summarize(rep.load(td))
    assert s['rows'] == 7 and s['valid'] == 6, s
    assert s['growth']['pin_above'][0] == ['chunk_shell(3008)', 250000], s['growth']
    assert s['minutes'][0]['below_top'] == [0x805fffe0, 'chunk_shell(3008)']
    assert s['below_top_changes'] == 2, s['below_top_changes']
    assert s['persistent_big'][0] == [0x80500020, 6, 65536]
    shared = rep.namer([dict(sizes=[3000, 3001, 0, 0, 0, 0])])
    assert shared(3008) == 'chunk_shell/far_skin(3008)' and shared(99) == '99'
    late = [row(60000, 0), dict(row(120000, 0), pin_above=[[4000, 1, 90000]])]
    assert all(n != '4000' for n, _ in rep.summarize(late)['growth']['pin_above'])
    assert rep.chunk_bytes(3000) == 3008 and rep.chunk_bytes(1) == 16 and rep.chunk_bytes(24) == 32
    assert rep.main(['x', str(tape)]) == 0
    assert s['minutes'][0]['filebuf'] is None  # pre-C27 rows carry no filebuf
    fb = [dict(row(60000, 0), filebuf=[40, 0, 16, 19, 20])]
    assert rep.summarize(fb)['minutes'][0]['filebuf'] == [40, 0, 16, 19, 20]
    print('PASS report: names the growing pinner from the size table')
