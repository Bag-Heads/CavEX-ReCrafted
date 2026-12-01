"""Live parser gate: robot-owned stuck ticks survive skipped diagnostics."""
import importlib.util
import hashlib
import json
from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
source = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "tools/wii_telemetry_server.py"
print(f"Collector code ran: {source}; SHA256={hashlib.sha256(source.read_bytes()).hexdigest()}")
spec = importlib.util.spec_from_file_location("robot_collector", source)
m = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = m
spec.loader.exec_module(m)


def feed(c, ms, tick, stuck_ticks=0, **changes):
    row = dict(event="robot_route", run_id=c.args.run_id, up_ms=ms, tick=tick, brake=True,
               has_target=False, capture=True, stuck_ticks=stuck_ticks)
    row.update(changes)
    m.ingest_telemetry_line(c, json.dumps(row))


def main():
    with tempfile.TemporaryDirectory() as td:
        out = Path(td)
        def collector(name, profile="split_play_8m"):
            return m.Collector(m._selftest_args(out / name, name, profile,
                                              expected_build="", duration=0))
        c = collector("stuck")
        feed(c, 1000, 200, 180)
        assert not c.done, "180 stuck robot ticks must not fail"
        feed(c, 2000, 220, 200)
        assert c.done and c.failure_class == "robot_no_route_target"
        c.write_result()
        result = json.loads((c.out / "FAIL.json").read_text())
        assert result["failure_class"] == "robot_no_route_target", result
        assert result["reason"] == ("robot brake=1 has_target=0 capture=1 for 200 robot ticks "
                                    "(limit 200, robot tick 220)"), result
        assert len((c.out / "telemetry.ndjson").read_text().splitlines()) == 2
        c = collector("gap")
        feed(c, 1000, 40)
        feed(c, 900000, 18000, 200)
        assert c.done and c.failure_class == "robot_no_route_target", "lost rows cannot reset robot time"
        c = collector("single")
        feed(c, 900000, 18000, 200)
        assert c.done and c.failure_class == "robot_no_route_target", "one cumulative row suffices"
        c = collector("zero")
        for i in range(40):
            feed(c, 1000+i*10000, 40+i*200)
        assert not c.done, "zero stuck_ticks must never fail"
        c = collector("warmup")
        feed(c, 1000, 20, 200)
        assert not c.done, "robot warmup is excluded"
        c = collector("sibling", "far_walk_6m")
        feed(c, 1000, 240, 200)
        feed(c, -1, -1, True, brake=0)
        assert not c.done
        c = collector("missing")
        row = dict(event="robot_route", run_id=c.args.run_id, up_ms=1000, tick=40,
                   brake=True, has_target=False, capture=True)
        m.ingest_telemetry_line(c, json.dumps(row))
        assert c.done and c.failure_class == "robot_route_invalid"
        for name, changes in (("bool_stuck", {"stuck_ticks": True}),
                              ("negative_stuck", {"stuck_ticks": -1}),
                              ("bool_ms", {"up_ms": True}),
                              ("negative_ms", {"up_ms": -1}),
                              ("bool_tick", {"tick": True}),
                              ("negative_tick", {"tick": -1}),
                              ("brake", {"brake": 1}),
                              ("target", {"has_target": 0}),
                              ("capture", {"capture": 1})):
            c = collector(name)
            row = dict(event="robot_route", run_id=c.args.run_id, up_ms=1000, tick=40,
                       brake=True, has_target=False, capture=True, stuck_ticks=0)
            row.update(changes)
            m.ingest_telemetry_line(c, json.dumps(row))
            assert c.done and c.failure_class == "robot_route_invalid", name
    print("PASS robot_no_route_target: robot ticks 180/200, gaps, zero, sibling isolation, invalid fields")



if __name__ == "__main__":
    main()
