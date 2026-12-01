"""HARNESSEND: real b12b_pswt EOF is normal; B11 -104 remains a failure.

b12b_pswt.ndjson.gz is the byte-exact 2026-11-09 telemetry-wire.bin
(SHA256 f853bd7f26517fba6042a5cf92df35848eec3ed79f8ff49594a3fa86beb73cb4).
B11 contains verbatim b11_ps telemetry.ndjson rows except g9_cpu samples
(the CPU observer is not a transport input). Traces were recovered at the next boots, b12b_pq0 and b11_ps2;
only the matching run's trace is copied to the isolated replay output.
These are offline transport checks, never replacement Wii PASS artifacts.
"""
import argparse
import gzip
import hashlib
import importlib.util
import json
from pathlib import Path
import sys
import tempfile
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))

FIXTURES = ROOT / 'tests/fixtures/harness_end'


def replay(m, rows, trace='', tail=b'', socket_error=None):
    class EndSocket:
        def __init__(self):
            self.records = iter(rows)
            self.pending = b''
            self.tail = tail
            self.now = 100.0

        def __enter__(self):
            return self

        def __exit__(self, *args):
            pass

        def settimeout(self, seconds):
            assert seconds == 0.25

        def recv(self, size):
            if not self.pending:
                row = next(self.records, None)
                if row is None:
                    if self.tail:
                        row, self.tail = self.tail, b''
                    elif socket_error is not None:
                        raise socket_error
                    else:
                        return b''
                try:
                    if json.loads(row).get('event') == 'heartbeat':
                        self.now += 0.9
                except json.JSONDecodeError:
                    pass  # Preserve every raw byte for the real parser.
                self.pending = row
            data, self.pending = self.pending[:size], self.pending[size:]
            return data

    sock = EndSocket()
    boot = json.loads(rows[0])
    with tempfile.TemporaryDirectory() as td:
        out = Path(td)
        if trace:
            (out / 'cw_tel_trace.txt').write_text(trace)
        args = m._selftest_args(out, boot['run_id'], boot['profile'],
            expected_build=boot['build_id'], duration=300, connect_timeout=1,
            tcp_connect_host='socket-double', tcp_connect_port=1)
        with patch.object(m.socket, 'create_connection', return_value=sock), \
             patch.object(m.time, 'monotonic', side_effect=lambda: sock.now):
            rc = m.run_tcp_pull(args)
        path = out / ('FAIL.json' if rc else 'PASS.json')
        report = json.loads(path.read_text())
        print('REPLAY', boot['run_id'], 'transport=', report.get('telemetry_end'),
              'verdict=', report['status'], report.get('failure_class'))
        return report


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--collector', type=Path, default=ROOT / 'tools/wii_telemetry_server.py')
    args = ap.parse_args()
    spec = importlib.util.spec_from_file_location('normal_end_collector', args.collector)
    m = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = m
    spec.loader.exec_module(m)
    raw = gzip.decompress((FIXTURES / 'b12b_pswt.ndjson.gz').read_bytes())
    assert hashlib.sha256(raw).hexdigest() == 'f853bd7f26517fba6042a5cf92df35848eec3ed79f8ff49594a3fa86beb73cb4'
    rows = raw.splitlines(keepends=True)
    trace = (FIXTURES / 'b12b_pswt.trace').read_text()
    report = replay(m, rows, trace)
    assert report.get('telemetry_end', {}).get('classification') == 'normal_end', report.get('failure_class')
    # The current judge separately requires profile_done. Never invent it.
    assert report['status'] == 'FAIL' and report['failure_class'] == 'completion_tail_incomplete'
    assert report['completion_tail']['missing'] == ['profile_done']
    assert report['heartbeats'] == 300
    assert replay(m, rows)['telemetry_end']['classification'] == 'normal_end'
    b11 = gzip.decompress((FIXTURES / 'b11_ps.ndjson.gz').read_bytes()).splitlines(keepends=True)
    death = (FIXTURES / 'b11_ps.trace').read_text()
    report = replay(m, b11, death)
    assert report['status'] == 'FAIL' and report['telemetry_end']['classification'] == 'link_failure'
    # A fatal trace overrides even an otherwise complete/healthy tape.
    own_death = death.replace('b11_ps_s1205', 'b12b_pswt_s1205')
    for label, data, evidence, tail, error in (
        ('death after full window', rows, own_death, b'', None),
        ('errno despite reason 2', rows, trace.replace('errno=0', 'errno=-104', 1), b'', None),
        ('early close', rows[:50], trace, b'', None),
        ('partial tail', rows, trace, b'{"event":', None),
        ('socket reset', rows, trace, b'', ConnectionResetError(104, 'reset')),
    ):
        report = replay(m, data, evidence, tail, error)
        assert report['status'] == 'FAIL', label
        assert report['telemetry_end']['classification'] != 'normal_end', label
    print('PASS normal end, retained missing-profile evidence, B11 -104 and negative EOF cases')


if __name__ == '__main__':
    main()
