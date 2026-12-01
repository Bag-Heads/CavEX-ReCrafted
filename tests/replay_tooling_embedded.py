"""Run embedded Python scenarios only; explicitly excludes native/UDP anchor test."""
import sys
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import wii_telemetry_server as srv


def excluded_anchor():
    print('NOT RUN: anchor_selftest native formatter and UDP transport (tooling scope)')


# The one subprocess in the remaining selftest checks rejected CLI arguments.
# Exercise that parser directly, so this offline subset cannot open a socket
# or launch a native helper even if argument validation regresses.
def rejected_cli(command, **kwargs):
    import contextlib
    import io
    import subprocess
    assert command[:2] == [sys.executable, srv.__file__]
    stderr = io.StringIO()
    with contextlib.redirect_stderr(stderr), patch.object(sys, 'argv', command[1:]):
        try:
            srv.main()
        except SystemExit as exc:
            return subprocess.CompletedProcess(command, exc.code, '', stderr.getvalue())
    raise AssertionError('unsupported release arguments unexpectedly accepted')


with patch.object(srv, 'anchor_selftest', excluded_anchor), \
     patch.object(srv.subprocess, 'run', rejected_cli), \
     patch.object(srv, 'run', side_effect=AssertionError('live collection forbidden')), \
     patch.object(srv.socket, 'socket', side_effect=AssertionError('network forbidden')):
    assert srv.selftest() == 0
print('PASS embedded Python scenarios; NOT a full native/transport selftest PASS')
