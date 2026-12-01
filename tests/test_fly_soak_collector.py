"""fly_soak diagnostic lines ride the watchdog_dump channel (the game has no
other free-text telemetry line). The collector must record them (fly_soak.txt
+ info_lines) and NOT fail the run -- while staying fail-closed: a real
watchdog dump (any other cause) and a 'fault' dump (even with cause fly_soak)
still FAIL. Round B2 on the Wii needed a clone-only whitelist patch for this.
"""
import importlib.util
import json
from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
spec = importlib.util.spec_from_file_location("fly_soak_collector", ROOT / "tools/wii_telemetry_server.py")
collector = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = collector
spec.loader.exec_module(collector)


def _dump(kind, cause, text, dump_id=1, seq=0, last=True):
    return dict(event=kind, run_id="fly", cause=cause, dump_id=dump_id, seq=seq, last=last, text=text)


def _collect(events, td):
    c = collector.Collector(collector._selftest_args(
        Path(td), "fly", "far_walk_6m", expected_build="", duration=0))
    for ev in events:
        if c.done:
            break
        assert not collector.ingest_telemetry_line(c, json.dumps(ev))
    return c


def test_fly_soak_is_informational():
    with tempfile.TemporaryDirectory(prefix="cw-fly-soak-") as td:
        armed = "[fly_soak] armed: 5 min straight at y>=112 heading 0.00 rad"
        done = "[fly_soak] done t=300s dist=2100.0 expected>=1700.0 chunk_wait total=0ms"
        c = _collect([
            _dump("watchdog_dump", "fly_soak", armed, dump_id=1),
            # a chunked line: two seqs, last on the second
            _dump("watchdog_dump", "fly_soak", "[fly_soak] progress t=10s ", dump_id=2, seq=0, last=False),
            _dump("watchdog_dump", "fly_soak", "dist=72.1 chunk_wait total=0ms", dump_id=2, seq=1, last=True),
            _dump("watchdog_dump", "fly_soak", done, dump_id=3),
        ], td)
        assert not c.done and c.failure_class is None, c.fail_reason
        lines = c.info_lines["fly_soak"]
        assert lines == [armed, "[fly_soak] progress t=10s dist=72.1 chunk_wait total=0ms", done]
        on_disk = (Path(td) / "fly_soak.txt").read_text(encoding="utf-8").splitlines()
        assert on_disk == lines
        assert c.fly_soak_armed and c.fly_soak_done and not c.fly_soak_fail_lines
        # The dump channel's fault state is untouched (no dump file, no timer).
        assert not c.dumps.get(("watchdog_dump", "fly_soak", 1))
        # End of run: armed AND done -> the soak does not veto the PASS.
        c.pass_reason = "test: run complete"
        c.write_result()
        assert c.failure_class is None and c.pass_reason, (c.fail_reason, c.failure_class)
        print("PASS fly_soak dumps recorded, armed+done, no failure")


def test_fly_soak_fail_lines_fail_the_run():
    for line in ("[fly_soak] FAIL displacement: 3.0 blocks from the arm point after 30s, expected >= 194.0",
                 "[fly_soak] FAIL stalled: horizontal step < 0.05 b/tick for 100 ticks at (1.0,112.0,2.0), t=40s",
                 "[fly_soak] FAIL chunk_wait: column (-101,132) unloaded for 5050ms at (-100.5,112.0,132.2)",
                 "[fly_soak] REFUSED: dimension -1 is not the overworld (no sky to climb into); not armed"):
        with tempfile.TemporaryDirectory(prefix="cw-fly-soak-") as td:
            c = _collect([
                _dump("watchdog_dump", "fly_soak", "[fly_soak] armed: 5 min", dump_id=1),
                _dump("watchdog_dump", "fly_soak", line, dump_id=2),
                _dump("watchdog_dump", "fly_soak", "[fly_soak] done t=300s", dump_id=3),  # never reached
            ], td)
            assert c.done and c.failure_class == "fly_soak", (line, c.failure_class)
            assert c.fail_reason == line
            assert c.fly_soak_fail_lines == [line] and not c.fly_soak_done
    print("PASS every [fly_soak] FAIL/REFUSED line fails the run by name")


def test_fly_soak_armed_without_done_cannot_pass():
    with tempfile.TemporaryDirectory(prefix="cw-fly-soak-") as td:
        c = _collect([
            _dump("watchdog_dump", "fly_soak", "[fly_soak] armed: 5 min", dump_id=1),
            _dump("watchdog_dump", "fly_soak", "[fly_soak] progress t=10s dist=72.1", dump_id=2),
        ], td)
        assert not c.done
        c.pass_reason = "test: run complete"
        c.write_result()
        assert c.failure_class == "fly_soak" and "no '[fly_soak] done'" in c.fail_reason
        assert c.pass_reason is None
    with tempfile.TemporaryDirectory(prefix="cw-fly-soak-") as td:
        # No soak at all: nothing to require.
        c = _collect([], td)
        c.pass_reason = "test: run complete"
        c.write_result()
        assert c.failure_class is None and c.pass_reason
    print("PASS armed without done fails at result time; no soak needs no done")


def test_real_watchdog_still_fails():
    with tempfile.TemporaryDirectory(prefix="cw-fly-soak-") as td:
        c = _collect([
            _dump("watchdog_dump", "fly_soak", "[fly_soak] armed", dump_id=1),
            _dump("watchdog_dump", "HANG", "MAIN64 wedged", dump_id=2),
        ], td)
        assert c.done and c.failure_class == "watchdog_dump", (c.fail_reason, c.failure_class)
        assert "HANG" in c.fail_reason
        print("PASS a real watchdog_dump after fly_soak lines still FAILs")


def test_fault_with_fly_soak_cause_still_fails():
    with tempfile.TemporaryDirectory(prefix="cw-fly-soak-") as td:
        c = _collect([_dump("fault", "fly_soak", "crash text", dump_id=1)], td)
        assert c.done and c.failure_class == "fault", (c.fail_reason, c.failure_class)
        print("PASS fault dumps never ride the whitelist")


def test_unknown_cause_not_whitelisted():
    with tempfile.TemporaryDirectory(prefix="cw-fly-soak-") as td:
        c = _collect([_dump("watchdog_dump", "fly_soak2", "look-alike", dump_id=1)], td)
        assert c.done and c.failure_class == "watchdog_dump"
        print("PASS whitelist is an exact cause match")


def test_soak_idle_play_evidence_site():
    limits = {k: 1 for k in collector.SOAK_IP_LIMITS}
    ev = collector.SoakIdlePlayEvidence(limits)
    assert ev.fail is None
    ev.note(_dump("watchdog_dump", "fly_soak", "[fly_soak] progress"))
    assert ev.fail is None
    ev.note(_dump("watchdog_dump", "HANG", "wedged"))
    assert ev.fail == "watchdog"
    print("PASS SoakIdlePlayEvidence: fly_soak ignored, HANG fails")


if __name__ == "__main__":
    test_fly_soak_is_informational()
    test_fly_soak_fail_lines_fail_the_run()
    test_fly_soak_armed_without_done_cannot_pass()
    test_real_watchdog_still_fails()
    test_fault_with_fly_soak_cause_still_fails()
    test_unknown_cause_not_whitelisted()
    test_soak_idle_play_evidence_site()
    print("PASS test_fly_soak_collector")
