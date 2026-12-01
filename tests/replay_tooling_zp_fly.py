"""Replay original ZP S8 motion fields without changing its historical verdict.

Usage: python -I tests/replay_tooling_zp_fly.py <telemetry.ndjson>
Reports the source hash and both current walking and explicit S8 judgments.
Only the distance component is tested, never overall hardware acceptance.
"""
import hashlib
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from soak_distance import SoakDistance

tape = Path(sys.argv[1])
raw = tape.read_bytes()
fly = SoakDistance('far_walk_6m', 7200, policy='fly-s8')
walking = SoakDistance('far_walk_6m', 7200)
count = 0
for line in raw.splitlines():
    event = json.loads(line)
    if event.get('event') == 'heartbeat':
        assert event['run_id'] == 'zp_fly_s12345'
        assert event['profile'] == 'far_walk_6m'
        assert event['build_id'] == '4ec32e6_11.05'
        fly.note(event)
        walking.note(event)
        count += 1
report = dict(source=str(tape), sha256=hashlib.sha256(raw).hexdigest(),
              heartbeats=count, scope='distance replay only; original FAIL unchanged',
              fly=fly.report(), current_walking=walking.report())
print(json.dumps(report, indent=2))
assert count == 7157
assert report['fly']['status'] == 'PASS', report['fly']['error']
