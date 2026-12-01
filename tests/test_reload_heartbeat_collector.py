"""RELOADBEAT: the loader-service heartbeats pass the pinned collector.

B69 b69b9_pj (#44 SHIP new_player_journey) failed "heartbeat stale for >5s"
while a pack Apply re-decoded the imported Beta sounds on the main thread
(b69c2_pjdiag: audio_reload ms 5917 after music_reload ms 2549). The device
fix emits the normal heartbeat from the loaders' service during the declared
WDM_PACK_RELOAD phase.

This test runs tests/test_reload_heartbeat.c (--rows): main.c's loader
service code (sliced verbatim) runs a real-time 9 s reload in a measured
split_play_8m anchor context, and every heartbeat row was delivered by the
REAL emitter -> heartbeat lane -> async sender, tagged with its delivery time.

1. Stale rule: each row goes through the collector's own live line parser
   (ingest_telemetry_line) with the collector's monotonic clock set to that
   time; Collector.tick (limit 5 s, unchanged) runs every 100 ms in between.
   With the loader beats: no verdict. Control without them: the b69b9_pj
   verdict heartbeat_stale_after_start. (The rows are relabelled
   heartbeat_selftest here so only the stale rule grades them.)
2. HBDUP r2: the same rows through the collector's REAL
   Collector.note_guest_progress in split_play_8m with anchor_measuring true
   (the check behind collector "more than one same-frame resample"). With the
   loader beats' honest anchor clock: accepted as progress. Control, the r1
   behaviour (anchor_ms frozen at main's last note while frame_counter is
   frozen): fails guest_progress_invalid.

Usage: test_reload_heartbeat_collector.py <path to test_reload_heartbeat exe>
"""
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
spec = importlib.util.spec_from_file_location(
    "rbeat_collector", ROOT / "tools/wii_telemetry_server.py")
collector = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = collector
spec.loader.exec_module(collector)

WDM_PACK_RELOAD = 21  # source/platform/watchdog.h, wii/watchdog.c MAIN_NM


class FakeClock:
    def __init__(self):
        self.now = 1000.0

    def __call__(self):
        return self.now


def rows_from_exe(exe):
    out = subprocess.run([exe, "--rows"], check=True, capture_output=True,
                         text=True).stdout
    rows = []
    for line in out.splitlines():
        # Only "<t_ms>\t<row>" lines; the PC emitter also echoes anchor
        # heartbeats on stdout and the scenarios print PASS lines.
        if "\t" not in line:
            continue
        t, row = line.split("\t", 1)
        rows.append((int(t), row))
    assert rows, "no heartbeat rows"
    return rows


def replay(rows, out):
    clock = FakeClock()
    real = collector.time.monotonic
    collector.time.monotonic = clock
    try:
        base = clock.now
        c = collector.Collector(collector._selftest_args(
            out, "rbeat", "heartbeat_selftest", expected_build=None))
        t_ms = rows[0][0]
        for at, line in rows:
            while t_ms < at:
                t_ms = min(at, t_ms + 100)
                clock.now = base + t_ms / 1000.0
                c.tick()
            assert not collector.ingest_telemetry_line(c, line)
            c.tick()
        return c
    finally:
        collector.time.monotonic = real


def hbdup(rows, out):
    c = collector.Collector(collector._selftest_args(
        out, "rbeat", "split_play_8m", expected_build=None))
    previous = None
    for _, line in rows:
        event = json.loads(line)
        assert event["anchor_measuring"] is True
        c.last_heartbeat_event = previous if previous is not None else {}
        c.note_guest_progress(event)
        if c.fail_reason:
            return c
        previous = event
    return c


def freeze_anchor(rows):
    """r1 behaviour: inside one stalled main frame every loader beat carried
    main's last noted anchor_ms (and the same frozen frame_counter)."""
    frozen, first = [], None
    for at, line in rows:
        event = json.loads(line)
        if event["wd_main"] == WDM_PACK_RELOAD:
            if first is None:
                first = event
            assert event["frame_counter"] == first["frame_counter"]
            event["anchor_ms"] = first["anchor_ms"]
        else:
            first = None
        frozen.append((at, json.dumps(event, separators=(",", ":"))))
    return frozen


def relabel(rows):
    return [(at, line.replace('"profile":"split_play_8m"',
                              '"profile":"heartbeat_selftest"'))
            for at, line in rows]


def main():
    rows = rows_from_exe(sys.argv[1])
    reload_rows = [r for r in rows if f'"wd_main":{WDM_PACK_RELOAD},' in r[1]]
    assert len(reload_rows) >= 7, len(reload_rows)
    with tempfile.TemporaryDirectory() as td:
        c = replay(relabel(rows), Path(td))
        assert not c.fail_reason, (c.failure_class, c.fail_reason)
        assert c.hb_count == len(rows), (c.hb_count, len(rows))
        print(f"PASS stale rule with loader beats: {c.hb_count} heartbeats "
              f"parsed, {len(reload_rows)} with wd_main {WDM_PACK_RELOAD}, "
              f"no verdict at {c.args.stale_timeout}s")
    without = [r for r in rows if r not in reload_rows]
    with tempfile.TemporaryDirectory() as td:
        c = replay(relabel(without), Path(td))
        assert c.failure_class == "heartbeat_stale_after_start", (
            c.failure_class, c.fail_reason)
        print(f"PASS stale control without loader beats: {c.fail_reason!r}")
    with tempfile.TemporaryDirectory() as td:
        c = hbdup(rows, Path(td))
        assert not c.fail_reason, (c.failure_class, c.fail_reason)
        assert len(c.guest_progress) == len(rows), len(c.guest_progress)
        assert c.same_frame_resamples == 0
        print(f"PASS HBDUP split_play_8m measured: {len(c.guest_progress)} "
              f"progress samples, 0 same-frame resamples")
    with tempfile.TemporaryDirectory() as td:
        c = hbdup(freeze_anchor(rows), Path(td))
        assert c.failure_class == "guest_progress_invalid", (
            c.failure_class, c.fail_reason)
        print(f"PASS HBDUP control with r1 frozen anchor_ms: {c.fail_reason!r}")


if __name__ == "__main__":
    main()
