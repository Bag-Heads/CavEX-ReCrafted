"""Replay the complete, unchanged b13_s2 telemetry-wire.bin through the live parser.

The second fixture contains the original boot + 1012 g9_tick_boost wire rows
from b12b_boostON (full-wire SHA256 b180de7ac74614c4ac0f8b7b01bc3b27a34bef51fb8fe68aac7c4ae44a57a0bf).
These are collector routing proofs, never replacement hardware PASS artifacts.
"""
import argparse
import gzip
import hashlib
import importlib.util
import json
from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FIXTURES = ROOT / 'tests/fixtures/churncollect'
KINDS = ('mem1_churn', 'dl_diag', 'carve_first_fail', 'g9_tick_boost')


def replay(m, raw, expected):
    rows = [json.loads(line) for line in raw.splitlines() if line.strip()]
    boot = next(row for row in rows if row['event'] == 'boot')
    with tempfile.TemporaryDirectory() as td:
        c = m.Collector(m._selftest_args(Path(td), boot['run_id'], boot['profile'],
                                       expected_build=boot['build_id'], duration=1800,
                                       soak_minutes=30))
        for line in raw.decode('utf-8').splitlines(keepends=True):
            assert not m.ingest_telemetry_line(c, line)
        saved = [json.loads(line) for line in c.telemetry_path.read_text().splitlines()]
        for kind in KINDS:
            source = [row for row in rows if row['event'] == kind]
            output = [row for row in saved if row['event'] == kind]
            print(f'{boot["run_id"]} {kind}: wire={len(source)} collected={len(output)}', flush=True)
            assert len(source) == expected[kind]
            assert output == source, f'{kind}: {len(output)} of {len(source)} retained'
        if expected['mem1_churn']:
            churn = c.sp8_diag.summary()['mem1_churn']
            source = [row for row in rows if row['event'] == 'mem1_churn']
            assert churn['records'] == 31 and churn['malformed'] == 0
            assert churn['first'] == source[0] and churn['last'] == source[-1]
            assert c.sp8_diag.summary()['graded'] is False
            # The real allocation/spill/truncation failure remains a failure.
            assert c.fail_reason, 'diagnostic routing must not make this real failing tape PASS'
            print('retained failure:', c.fail_reason)
            assert c.write_result() == 1
            report = json.loads((Path(td) / 'FAIL.json').read_text())
            assert report['failure_class'] == 'anchor_feasibility_failed'
            assert report['sp8_diag']['mem1_churn'] == churn
            # No broad identity bypass: explicitly stale diagnostics and
            # identity-free heartbeats / other observers retain their rules.
            count = len(saved)
            for row in (dict(source[0], run_id='stale-run'),
                        {'event': 'heartbeat', 'tick': 999999},
                        {'event': 'dl_diag', 'v': 1},
                        {'event': 'g9_tick_boost', 'v': 1}):
                c.process(row)
            assert len(c.telemetry_path.read_text().splitlines()) == count
            prior_hb = c.hb_count
            c.process({'event': 'mem1_churn', 'v': 999, 'sites': None})
            assert len(c.telemetry_path.read_text().splitlines()) == count
            c.process({'event': 'mem1_churn', 'v': 999, 'sites': None, 'run_id': boot['run_id']})
            assert len(c.telemetry_path.read_text().splitlines()) == count + 1
            assert c.sp8_diag.summary()['mem1_churn']['malformed'] == 1
            assert c.hb_count == prior_hb
            print('PASS ungraded churn summary, stale identity rejection and unchanged heartbeat count')


def frag2(m):
    # v1 remains readable; v2 records are preserved without changing gates.
    names = ("chunk", "region", "publication", "entity_index", "record", "io", "mesh",
             "zlib", "mem2_libc", "region_file")
    row = dict(event="mem1_churn", v=2, up_ms=60000, prior_emit_us_max=199,
               sites={k: [7, 7, 4096] for k in names}, nbt_parse=[100, 5000],
               nbt_tree_frees=100, heap_valid=1, holes=[1, 2, 3, 4, 5],
               hole_bytes=[64, 256, 4096, 65536, 131072])
    d = m.SP8DiagnosticEvidence()
    d.note(row)
    assert d.mem1_churn["records"] == 1 and d.mem1_churn["last"] == row
    unavailable = dict(row, heap_valid=0)
    del unavailable["holes"]; del unavailable["hole_bytes"]
    d.note(unavailable)
    assert d.mem1_churn["records"] == 2 and d.mem1_churn["last"] == unavailable
    for bad in (dict(row, heap_valid=False), dict(row, holes=[0]),
                dict(row, nbt_tree_frees=-1), dict(row, hole_bytes=None),
                dict(row, heap_valid=0), dict(row, v=3)):
        d.note(bad)
    assert d.mem1_churn["records"] == 2 and d.mem1_churn["malformed"] == 6
    assert d.summary()["graded"] is False
    print("PASS FRAG2 v2 counters/histogram, unavailable heap, malformed records remain ungraded")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--collector', type=Path, default=ROOT / 'tools/wii_telemetry_server.py')
    args = ap.parse_args()
    sys.path.insert(0, str(ROOT / 'tools'))
    spec = importlib.util.spec_from_file_location('churn_collector', args.collector)
    m = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = m
    spec.loader.exec_module(m)
    frag2(m)
    raw = gzip.decompress((FIXTURES / 'b13_s2.wire.gz').read_bytes())
    assert hashlib.sha256(raw).hexdigest() == 'c00400032d076abb9a683f836a0cedf4b68e9a9aebda45f027ce9a9314f27ed2'
    replay(m, raw, dict(zip(KINDS, (31, 1811, 1, 0))))
    boost = gzip.decompress((FIXTURES / 'b12b_boostON.observers.gz').read_bytes())
    assert hashlib.sha256(boost).hexdigest() == '529c57b53a448621889daafdedaea9ee006aa9a9cdd0f8cfb46568a77c63d8b0'
    replay(m, boost, dict(zip(KINDS, (0, 0, 0, 1012))))
    print('PASS CHURNCOLLECT: every original diagnostic value retained')


if __name__ == '__main__':
    main()
