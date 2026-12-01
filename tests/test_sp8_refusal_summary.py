"""B12: missing heartbeat refusal field must not disguise heap_probe's 22."""
import importlib.util
import json
from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
spec = importlib.util.spec_from_file_location("sp8_refusals", Path(sys.argv[1]) if len(sys.argv) > 1
                                         else ROOT / "tools/wii_telemetry_server.py")
module = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = module
spec.loader.exec_module(module)

with tempfile.TemporaryDirectory() as td:
    out = Path(td)
    c = module.Collector(module._selftest_args(out, "sp8", "split_play_8m",
                                             expected_build="", duration=0))
    # Values from b12_sp8's last real heap_probe, before the terminal failure.
    probe = dict(event="heap_probe", run_id="sp8", up_ms=847530985640,
                 valid=True, mem2_refusals=22)
    module.ingest_telemetry_line(c, json.dumps(probe))
    c.write_result()
    result = json.loads((out / "FAIL.json").read_text())
    assert result.get("mem2_refusals") == 22, "B12 heap_probe22 was omitted/zeroed in non-soak summary"
    assert result["mem2_refusals_observation"] == dict(event="heap_probe", up_ms=847530985640)
    c.sp8_diag.note(dict(event="heartbeat", up_ms=847531009758))
    assert c.sp8_diag.mem2_refusals == 22  # absent is not a newer zero
    c.sp8_diag.note(dict(event="mem2_census", up_ms=847531010000, mem2_refusals=25))
    c.sp8_diag.note(probe)  # out-of-order older probe cannot erase the maximum
    assert c.sp8_diag.mem2_refusals == 25
    assert c.sp8_diag.refusal_observation["event"] == "mem2_census"
    empty = module.SP8DiagnosticEvidence()
    empty.note(dict(event="heartbeat", up_ms=1))
    assert empty.mem2_refusals is None
    empty.note(dict(event="heap_probe", up_ms=2, mem2_refusals=0))
    assert empty.mem2_refusals == 0
print("PASS SP8 refusal summary: B12 observed22 retained; missing != zero; later25 wins")
