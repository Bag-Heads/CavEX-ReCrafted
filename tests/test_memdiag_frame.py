"""C20 wiring + actual telemetry/ring/sender replay of recorded B16 cadence.

The tape fixture contains successful wire rows, not unobserved offers. Thus
this measures interference in the documented model, not actual Wii tel_drop.
"""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser()
ap.add_argument('--exe', required=True)
ap.add_argument('--source-root', type=Path, default=ROOT)
ap.add_argument('--wiring-only', action='store_true')
args = ap.parse_args()

def function(text, name):
    start = text.index(name + '(')
    start = text.rfind('\n', 0, start) + 1
    opening = text.index('{', start)
    depth = 1
    pos = opening + 1
    while depth:
        depth += (text[pos] == '{') - (text[pos] == '}')
        pos += 1
    return text[start:pos]

main = (args.source_root / 'source/main.c').read_text(encoding='utf8')
tel = (args.source_root / 'source/platform/hw_telemetry.c').read_text(encoding='utf8')
pool = function(main, 'memdiag_pool_emit')
anchor = function(main, 'anchor_pool_fill')
assert 'hw_telemetry_emit_observer(' not in pool, 'pool still offers during heartbeat assembly'
assert main.count('hw_telemetry_diag_frame_end();') == 1, 'one main-loop offer point required'
tail = main.index('hw_telemetry_diag_frame_end();')
assert main.rfind('g9_probe_main_frame(false);', 0, tail) > main.rfind('gfx_finish(true);', 0, tail)
assert main.index('SERVICE_OBSERVER(service_observer_state(SO_SHUTDOWN))', tail) > tail
assert 'if(!out->enabled)' in anchor and 'mem2_pool_column_events_flush();' in anchor
assert 'mem2_pool_column_occupancy(' in anchor and 'mem2_pool_stats(' not in pool
assert 'mem2_stat_carve_free_kb_diag(' in function(main, 'hw_mem2_free_kb_probe')
for name in ('hw_telemetry_emit_column_pool_grow', 'hw_telemetry_emit_column_pool_shrink'):
    assert 'hw_telemetry_emit_observer_retry(line)' in function(tel, name), name
cache = function(tel, 'preconnect_store')
assert cache.index('cw_tel_is_memdiag(line)') < cache.index('s_pre_stored++')
mem = (args.source_root / 'source/platform/mem2.c').read_text(encoding='utf8')
assert 'memdiag' not in function(mem, 'mem2_carve_largest_allocatable_bytes')
assert 'mem2_diag_validate_locked' not in function(mem, 'mem2_memdiag_capture_locked')
free_probe = function(mem, 'mem2_carve_free_bytes_with_pool')
assert free_probe.count('mem2_lock();') == 1 and free_probe.count('mem2_unlock();') == 1
assert free_probe.index('mem2_lock();') < free_probe.index('mem2_memdiag_pool_locked(diag)') < free_probe.index('mem2_unlock();')
print('PASS actual main-loop wiring: single final offer, original event gate, one pool lock, no cache, pure checkpoint probe', flush=True)
if args.wiring_only:
    raise SystemExit(0)

fixture = json.loads((ROOT / 'tests/fixtures/memdiag-b16-cadence.json').read_text())
with tempfile.TemporaryDirectory() as td:
    paths = []
    for name, tape in fixture['tapes'].items():
        path = Path(td) / (name + '.tsv')
        names = tape['names']
        with path.open('w') as out:
            for ms, events in tape['frames']:
                for event in events:
                    kind, event_name = names[event]
                    out.write(f'{ms} {kind} ' + json.dumps(dict(event=event_name, cadence=1), separators=(',', ':')) + '\n')
        print(f'{name}: source sha256={tape["sha256"]}, {sum(len(x[1]) for x in tape["frames"])} rows, {len(tape["frames"])} timestamp groups', flush=True)
        paths.append(str(path))
    subprocess.run([args.exe, '--memdiag-frame', *paths], check=True)
