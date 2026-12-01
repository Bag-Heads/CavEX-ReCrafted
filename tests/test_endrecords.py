"""Production completion wire through the unchanged collector, and main cadence."""
import argparse
import importlib.util
import json
import re
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--bin', type=Path, required=True)
    ap.add_argument('--cc', required=True)
    ap.add_argument('--main-source', type=Path, default=ROOT / 'source/main.c')
    ap.add_argument('--cadence-only', action='store_true')
    args = ap.parse_args()
    if not args.cadence_only:
        run = subprocess.run([str(args.bin), '--endrecords-only'], capture_output=True,
                             text=True, check=True)
        print(run.stdout, end='')
        print(run.stderr, end='')
        rows = [json.loads(x) for x in run.stdout.splitlines() if x.startswith('{')]
        sys.path.insert(0, str(ROOT / 'tools'))
        spec = importlib.util.spec_from_file_location('end_collector', ROOT / 'tools/wii_telemetry_server.py')
        m = importlib.util.module_from_spec(spec)
        sys.modules[spec.name] = m
        spec.loader.exec_module(m)
        with tempfile.TemporaryDirectory() as td:
            c = m.Collector(m._selftest_args(Path(td), 'end-full', 'perf_stress_5m',
                                           duration=1800, expected_build='end-build'))
            c.last_heartbeat_event = next(row for row in rows if row['event'] == 'heartbeat')
            assert c.completion_tail_missing() == ['mem2_census after final heartbeat', 'profile_done']
            for row in rows:
                if row['event'] in ('mem2_census', 'profile_done'):
                    c.process(row)
            assert c.completion_tail_missing() == [], c.completion_tail_missing()
            assert c.completion_done['completion_deferred'] > 0
            assert c.completion_done['completion_refused'] == 0
            print('PASS production full-ring wire: unchanged completion_tail accepts both records')

        run = subprocess.run([str(args.bin), '--boost-skips-only'], capture_output=True,
                             text=True, check=True)
        rows = [json.loads(x) for x in run.stdout.splitlines() if x.startswith('{')]
        for profile in (m.VEHICLE_SMOKE_PROFILE, m.OFFER_PISTON_PROFILE):
            with tempfile.TemporaryDirectory() as td:
                c = m.Collector(m._selftest_args(Path(td), 'boost-skip', profile,
                                               expected_build='end-build'))
                heartbeats = 0
                boosts = 0
                for row in rows:
                    if row.get('profile') != profile:
                        continue
                    if row['event'] == 'g9_tick_boost':
                        assert row['enabled'] is True
                        assert row['boost_skips'] == boosts
                        boosts += 1
                    if row['event'] == 'heartbeat' and row['tel_drop']:
                        assert heartbeats == 3 and boosts == 4
                        assert row['tel_drop'] == 1
                        m.ingest_telemetry_line(c, json.dumps(row) + '\n')
                        if profile == m.VEHICLE_SMOKE_PROFILE:
                            assert c.fail_reason == 'vehicle_heartbeat_fault', c.fail_reason
                        else:
                            assert c.offer_piston_fault_pending is not None
                        print(f'PASS {profile}: boost-ON stream stays clean; real drop still faults')
                        break
                    m.ingest_telemetry_line(c, json.dumps(row) + '\n')
                    if row['event'] == 'heartbeat':
                        heartbeats += 1
                    assert c.fail_reason is None, c.fail_reason
                    assert getattr(c, 'offer_piston_fault_pending', None) is None
                    assert c.max_tel_drop == 0
                else:
                    raise AssertionError(f'{profile}: missing real-drop negative control')

    # Compile both actual main.c timer updates. Identical irregular frames
    # must produce 1800 scheduled samples in a 1800-second window, without
    # inventing historical samples or emitting multiple samples per frame.
    source = args.main_source.read_text(encoding='utf-8')
    normal = re.search(r'(?m)^\s*(hw_last_heartbeat = [^;]+;)', source).group(1)
    waiting = re.search(r'(?m)^\s*(\*s_wait_hb.last = [^;]+;)', source).group(1)
    program = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
typedef uint64_t ptime_t;
static ptime_t time_add_ms(ptime_t t, unsigned ms) { return t + ms; }
static int32_t time_diff_ms(ptime_t from, ptime_t to) { return (int32_t)(to - from); }
static ptime_t now, hw_last_heartbeat;
static bool hw_heartbeat_sent;
static struct { ptime_t* last; bool* sent; } s_wait_hb;
static void normal(void) { NORMAL; }
static void waiting(void) { WAITING; }
int main(void) {
    unsigned failures = 0;
    for(unsigned wait = 0; wait < 2; wait++) {
        hw_last_heartbeat = 0; hw_heartbeat_sent = false;
        s_wait_hb.last = &hw_last_heartbeat; s_wait_hb.sent = &hw_heartbeat_sent;
        unsigned samples = 0, frames = 0;
        for(now = 0; now < 1800000; now += 16 + (++frames % 7 == 0)) {
            if(!hw_heartbeat_sent || now - hw_last_heartbeat >= 1000) {
                samples++;
                if(wait) waiting(); else normal();
                hw_heartbeat_sent = true;
            }
        }
        printf("cadence wait=%u samples=%u/1800\n", wait, samples);
        fflush(stdout);
        assert(samples == 1800);

        /* A frame stalls from 2000 to 7500 ms. Emit one current sample,
         * then wait a full second instead of replaying missed seconds. */
        hw_last_heartbeat = 2000; hw_heartbeat_sent = true;
        samples = 0; frames = 0;
        for(now = 7500; now < 8500; now += 16 + (++frames % 7 == 0)) {
            if(now - hw_last_heartbeat >= 1000) {
                samples++;
                if(wait) waiting(); else normal();
            }
        }
        printf("STALL wait=%u samples=%u/1 in [7500,8500) ms\n", wait, samples);
        if(samples != 1 || hw_last_heartbeat != 7500) failures++;
        now = 8500;
        if(now - hw_last_heartbeat >= 1000) {
            if(wait) waiting(); else normal();
        } else failures++;
        if(hw_last_heartbeat != 8500) failures++;
    }
    fflush(stdout);
    return failures ? 1 : 0;
}
'''.replace('NORMAL;', normal).replace('WAITING;', waiting)
    with tempfile.TemporaryDirectory() as td:
        src, exe = Path(td) / 'cadence.c', Path(td) / 'cadence.exe'
        src.write_text(program)
        subprocess.run([args.cc, '-std=c99', '-UNDEBUG', str(src), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print('PASS both production timers: steady 1800/1800, stalled frames skip missed seconds without a burst')


if __name__ == '__main__':
    main()
