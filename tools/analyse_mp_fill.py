"""Summarize cumulative mp_fill NDJSON. Percentiles are histogram upper bounds.

The first selected record is the baseline; only subsequent complete intervals
are included. Maxima are boot-cumulative upper bounds, not interval maxima.
Use separate --start-ms/--end-ms invocations for join and walking windows.
"""
import argparse
import csv
import json
import math
from pathlib import Path

MOD = 1 << 32
QUEUES = ('retained', 'events', 'light_updates', 'light_flood', 'mesher', 'mp_light_active')


def delta(a, b):
    return (a - b) % MOD


def percentile(hist, upper, percent):
    target = (sum(hist) * percent + 99) // 100
    if not target:
        return None
    count = 0
    for n, bound in zip(hist, upper):
        count += n
        if count >= target:
            return bound


def summarize(records):
    """One run/build/profile, ordered snapshots; all counters wrap modulo 2^32."""
    if len(records) < 2:
        raise ValueError('need at least two mp_fill snapshots per selected stream')
    first, last = records[0], records[-1]
    upper = first['upper_us']
    identity = lambda r: (r['run_id'], r['build_id'], r['profile'])
    for i, r in enumerate(records):
        if r['v'] != 1 or identity(r) != identity(first) or r['upper_us'] != upper:
            raise ValueError('mixed schema, identity or histogram bounds')
        if i and r['up_ms'] <= records[i - 1]['up_ms']:
            raise ValueError('non-increasing uptime: duplicate, reboot or reordered capture')
        if r['stages'].keys() != first['stages'].keys():
            raise ValueError('stage set changed within stream')
    stages = []
    for name, end in last['stages'].items():
        begin = first['stages'][name]
        if len(end) != len(upper) + 3 or len(begin) != len(end):
            raise ValueError('invalid stage histogram length')
        count = delta(end[0], begin[0])
        hist = [delta(a, b) for a, b in zip(end[3:], begin[3:])]
        coherent = sum(hist) == count
        stages.append(dict(stage=name, count=count,
            p50_upper_us=percentile(hist, upper, 50) if coherent else None,
            p95_upper_us=percentile(hist, upper, 95) if coherent else None,
            max_upper_us=end[2] if count else None,
            mean_us=delta(end[1], begin[1]) / count
                if count and count * end[2] < MOD else None,
            histogram_consistent=coherent))
    queues = [dict(queue=name, last=last['queues'][i][0],
        sampled_window_max=max(r['queues'][i][0] for r in records),
        boot_max=last['queues'][i][1]) for i, name in enumerate(QUEUES)]
    b = [delta(a, z) for a, z in zip(last['budget'][:5], first['budget'][:5])]
    tokens = dict(passes=b[0], offered=b[1], used=b[2], exhausted=b[3],
        pass_mean_us=b[4] / b[0] if b[0] and b[0] * last['budget'][5] < MOD else None,
        pass_max_upper_us=last['budget'][5] if b[0] else None,
        tracking_dropped=delta(last.get('tracking_dropped', 0), first.get('tracking_dropped', 0)))
    tokens.update({f'used_{i if i < 9 else "gt8"}': delta(a, z)
        for i, (a, z) in enumerate(zip(last['used_hist'], first['used_hist']))})
    tokens.update({name: delta(a, z) for name, a, z in
        zip(('accepted', 'stale', 'retry'), last['outcomes'], first['outcomes'])})
    return stages, queues, [tokens]



def chunk_tables(records):
    """Keyed stage waits. Missing events remain missing; never invent a finish.

    Byte stamps are userspace recv observation, not server/network latency.
    'visible' is CPU render-list admission, draw is an actual list submission.
    Packet51 authoritative light is installed with voxels; it is not a relight.
    """
    packets, shells = {}, {}
    for r in records:
        if r['v'] != 1 or len(r['k']) != 7:
            raise ValueError('invalid mp_chunk schema')
        k = tuple(r['k'])
        identity = (r['run_id'], r['build_id'], r['profile'])
        col = (*identity, *k[:3], k[3], k[5])
        target = packets.setdefault(col, []) if k[4] == -1 else shells.setdefault((*col, k[4], k[6]), [])
        target.append(r)
    waits, reasons = [], []
    pairs = [('first_byte', 'last_byte'), ('last_byte', 'decode_event'),
             ('decode_event', 'retained'), ('retained', 'promote'),
             ('promote', 'inflated'), ('inflated', 'install'),
             ('install', 'authoritative_light'), ('install', 'mesh_admit'),
             ('mesh_admit', 'mesh_accept'), ('mesh_accept', 'draw'),
             ('install', 'visible'), ('visible', 'draw'), ('first_byte', 'draw')]
    for key, events in [*( (k, e) for k, e in packets.items()), *shells.items()]:
        column = key[:8]
        combined = events if len(key) == 8 else packets.get(column, []) + events
        stamps = {}
        for r in combined:
            stamps.setdefault(r['s'], r['t'])
        if len(key) == 10 and 'install' in stamps:
            for stage in ('promote', 'inflated'):
                earlier = [r['t'] for r in combined if r['s'] == stage
                           and delta(stamps['install'], r['t']) < MOD // 2]
                if earlier:
                    stamps[stage] = min(earlier, key=lambda t: delta(stamps['install'], t))
        context = dict(zip(('run_id', 'build_id', 'profile', 'connection', 'epoch',
                            'packet', 'x', 'z', 'y', 'incarnation'), key if len(key) == 10 else (*key, -1, 0)))
        # Column-only pairs must not be repeated for each vertical slice.
        for a, b in pairs:
            if (len(key) == 8) != (b in ('last_byte', 'decode_event', 'retained', 'promote', 'inflated')):
                continue
            us = delta(stamps[b], stamps[a]) if a in stamps and b in stamps else None
            if us is not None and us >= MOD // 2:
                us = None  # ambiguous wrap, reordered or mismatched generation
            waits.append(dict(context, stage=f'{a}->{b}', wait_us=us,
                              complete=us is not None, trace_dropped=max(r.get('drop', 0) for r in combined)))
        # Durations belong to the last observed gate, until the next gate/start.
        state = None
        for r in events:
            reason = r['r'] if r['s'] in ('wait', 'retained') else None
            terminal = r['s'] in ('promote', 'mesh_admit', 'mesh_accept', 'retire')
            if state and (reason is not None or terminal):
                elapsed = delta(r['t'], state['t'])
                if elapsed < MOD // 2:
                    reasons.append(dict(context, reason=state['r'], wait_us=elapsed,
                                        complete=True, end_stage=r['s']))
                state = None
            if reason is not None:
                state = r
        if state:
            reasons.append(dict(context, reason=state['r'], wait_us=None,
                                complete=False, end_stage='unobserved'))
    return waits, reasons


def write_chunk_tables(out_dir, records):
    waits, reasons = chunk_tables(records)
    for name, rows in (('chunks', waits), ('refusals', reasons)):
        if not rows:
            continue
        with (out_dir / (name + '.csv')).open('w', newline='', encoding='utf-8') as out:
            writer = csv.DictWriter(out, fieldnames=list(rows[0]))
            writer.writeheader()
            writer.writerows(rows)
    print('\nKeyed mp_chunk waits (exact userspace microseconds; missing finishes excluded):')
    print('| stage | completed | missing | mean_us | p50_us | p95_us | max_us |')
    print('|---|---|---|---|---|---|---|')
    for stage in dict.fromkeys(r['stage'] for r in waits):
        group = [r for r in waits if r['stage'] == stage]
        values = sorted(r['wait_us'] for r in group if r['complete'])
        if values:
            p = lambda q: values[max(0, math.ceil(len(values) * q) - 1)]
            print(f'| {stage} | {len(values)} | {len(group)-len(values)} | {sum(values)/len(values):.1f} | {p(.5)} | {p(.95)} | {values[-1]} |')
        else:
            print(f'| {stage} | 0 | {len(group)} | | | | |')
    totals = {}
    for r in reasons:
        t = totals.setdefault(r['reason'], [0, 0, 0])
        t[0] += 1
        t[1] += r['wait_us'] or 0
        t[2] += not r['complete']
    print('\nTop observed gates (summed chunk time, concurrent waits overlap):')
    for name, (count, us, missing) in sorted(totals.items(), key=lambda p: -p[1][1]):
        print(f'{name}: {us} us in {count} intervals; {missing} unfinished')
    print(f'Trace drops (boot cumulative): {max((r.get("drop", 0) for r in records), default=0)}')
    tracked = [r['untracked'] for r in records if 'untracked' in r]
    print(f'Tracking refusals (boot cumulative): {max(tracked) if tracked else "unavailable"}')
    return waits, reasons

def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('capture', type=Path)
    p.add_argument('--out-dir', type=Path, required=True)
    p.add_argument('--start-ms', type=int, default=0)
    p.add_argument('--end-ms', type=int, default=math.inf)
    args = p.parse_args(argv)
    streams = {}
    chunks = []
    for n, line in enumerate(args.capture.read_text(encoding='utf-8-sig').splitlines(), 1):
        if not line.strip():
            continue
        try:
            r = json.loads(line)
        except ValueError as exc:
            p.error(f'line {n}: {exc}')
        if r.get('event') == 'mp_chunk':
            chunks.append(r)
        if r.get('event') == 'mp_fill' and args.start_ms <= r['up_ms'] <= args.end_ms:
            key = (r['run_id'], r['build_id'], r['profile'])
            streams.setdefault(key, []).append(r)
    if chunks:
        # Do not filter raw wrapping stamps by heartbeat uptime.
        if args.start_ms != 0 or args.end_ms != math.inf:
            p.error("keyed trace windows require a separately cut capture (t is not up_ms)")
        args.out_dir.mkdir(parents=True, exist_ok=True)
        try:
            write_chunk_tables(args.out_dir, chunks)
        except (ValueError, KeyError, IndexError) as exc:
            p.error(str(exc))
    if not streams and chunks:
        return 0
    if not streams:
        p.error('no mp_fill records in selected window')
    tables = [[], [], []]
    for key, records in streams.items():
        try:
            summary = summarize(records)
        except (ValueError, KeyError, IndexError) as exc:
            p.error(f'{key}: {exc}')
        windows = [('selected', records, summary)]
        windows.extend(('interval', [a, b], summarize([a, b]))
            for a, b in zip(records, records[1:]))
        for kind, window, summary in windows:
            context = dict(zip(('run_id', 'build_id', 'profile'), key), window=kind,
                start_ms=window[0]['up_ms'], end_ms=window[-1]['up_ms'], snapshots=len(window))
            for table, rows in zip(tables, summary):
                table.extend(dict(context, **row) for row in rows)
    args.out_dir.mkdir(parents=True, exist_ok=True)
    print('First selected snapshot is baseline. p50/p95: inclusive bucket upper bounds;')
    print('max_upper_us/boot_max: boot-cumulative bounds. Missing values are unavailable/ambiguous.')
    for name, rows in zip(('stages', 'queues', 'tokens'), tables):
        with (args.out_dir / (name + '.csv')).open('w', newline='', encoding='utf-8') as out:
            w = csv.DictWriter(out, fieldnames=list(rows[0]))
            w.writeheader()
            w.writerows(rows)
        columns = list(rows[0])
        print('\n' + name + '\n')
        print('| ' + ' | '.join(columns) + ' |')
        print('|' + '|'.join('---' for _ in columns) + '|')
        for row in rows:
            if row['window'] == 'selected':
                print('| ' + ' | '.join('' if row[k] is None else str(row[k]) for k in columns) + ' |')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
