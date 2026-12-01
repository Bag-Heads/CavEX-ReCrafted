"""TRAVEL-FIX: travel_present rows are journaled with a verdict, never graded.

The row says how the loading notice was presented during one travel
checkpoint. Three situations must stay apart:
  healthy  new notice frames kept arriving (every gap under 0.1 s), however
           long the checkpoint took;
  frozen   the device was alive and the link up, but the picture stood still
           for 0.1 s or more (the row carries the scheduler samples);
  link loss  no row at all: that is the collector's socket-silence gate, whose
           5 s limit this card does not touch.
"""
import importlib.util
import json
from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
source = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / 'tools/wii_telemetry_server.py'
spec = importlib.util.spec_from_file_location('travel_present_collector', source)
m = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = m
spec.loader.exec_module(m)

# Lines exactly as the device formats them (test_hw_telemetry
# test_present_raw_admission) plus the emitter's run_id.
HEALTHY = ('{"event":"travel_present","v":1,"up_ms":51000,"seq":2,"lost":0,"token":5,'
           '"late":0,"frames":146,"gap_max_us":33402,"total_us":2440000,"s":[],"run_id":"tp"}')
FROZEN = ('{"event":"travel_present","v":1,"up_ms":62000,"seq":3,"lost":0,"token":7,'
          '"late":0,"frames":2,"gap_max_us":3391000,"total_us":3470000,"s":['
          '[100112,1,65,63,2,64,2147712000,2147713000,0,2,65,63,48000],'
          '[400300,1,63,63,3,64,2147712000,2147713000,2151000000,2,63,63,0]],"run_id":"tp"}')

assert m.travel_present_verdict(json.loads(HEALTHY)) == 'healthy'
assert m.travel_present_verdict(json.loads(FROZEN)) == 'frozen'
assert m.travel_present_verdict(dict(json.loads(HEALTHY), gap_max_us=100000)) == 'frozen'
assert m.travel_present_verdict(dict(json.loads(HEALTHY), gap_max_us=99999)) == 'healthy'
assert m.travel_present_verdict(dict(json.loads(HEALTHY), frames=0)) == 'no_frame'
assert m.travel_present_verdict(dict(json.loads(HEALTHY), v=2)) == 'malformed'
assert m.travel_present_verdict(dict(json.loads(HEALTHY), frames='x')) == 'malformed'
assert m.travel_present_verdict(dict(json.loads(HEALTHY), gap_max_us=True)) == 'malformed'
assert m.travel_present_verdict({'event': 'travel_present'}) == 'malformed'

for profile in ('split_nether_death_3m', 'split_dims_6m'):
    with tempfile.TemporaryDirectory() as td:
        args = m._selftest_args(Path(td), 'tp', profile, expected_build='build9')
        assert args.stale_timeout == 5, 'the five-second freeze gate is not this card\'s to change'
        c = m.Collector(args)
        journal = Path(td) / 'travel_present.ndjson'
        # link loss: no row arrives, nothing is invented
        assert not journal.exists()
        for line, verdict in ((HEALTHY, 'healthy'), (FROZEN, 'frozen')):
            c.process(json.loads(line))
            rows = [json.loads(r) for r in journal.read_text().splitlines()]
            assert rows[-1]['verdict'] == verdict and rows[-1]['token'] == json.loads(line)['token']
            # diagnostic only: no heartbeat, no pass, no failure, no liveness
            assert c.hb_count == 0 and not c.done and c.last_hb is None
        assert len(journal.read_text().splitlines()) == 2
        # the raw rows are in the ordinary telemetry journal too, unchanged
        raw = [json.loads(r) for r in c.telemetry_path.read_text().splitlines()]
        assert [r['event'] for r in raw] == ['travel_present'] * 2 and 'verdict' not in raw[0]
        # another run's row is rejected like every other stale row
        before = len(journal.read_text().splitlines())
        c.process(dict(json.loads(HEALTHY), run_id='old'))
        assert len(journal.read_text().splitlines()) == before
        print('PASS travel_present healthy / frozen journaled with verdict, ungraded, under', profile)
