"""SP8 diagnostic retention through the live parser and result writer."""
import importlib.util
import json
from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
spec = importlib.util.spec_from_file_location("sp8_collector", ROOT / "tools/wii_telemetry_server.py")
module = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = module
spec.loader.exec_module(module)


def main():
    row = dict.fromkeys(module.DL_DIAG_KEYS, 0)
    row.update(event="dl_diag", v=1, run_id="sp8", seq=1, bound=208,
               columns=[30, 0], orphan=[2, 192], old=[3, 288],
               scan=[128, 35, 250, 750], generation_basis="dirty",
               ov=[1, 2, 1020, 1, 2000, 976, 13, 10])
    failure = dict.fromkeys(module.CARVE_FIRST_FAIL_KEYS, 0)
    failure.update(event="carve_first_fail", v=1, run_id="sp8", tag=1,
                   requester=0x80012340, requested_bytes=82176,
                   free_bytes=14934 * 1024, largest_bytes=11969664, valid=True)
    assert len(json.dumps(row)) < 900 and len(json.dumps(failure)) < 900
    widest = dict(row, run_id="\x01" * 63)
    for key in module.DL_DIAG_KEYS: widest[key] = 0xFFFFFFFF
    for key, names in module.DL_DIAG_GROUPS.items(): widest[key] = [0xFFFFFFFF] * len(names)
    widest["ov"] = [0xFFFFFFFF] * len(module.OVERLAY_DIAG_KEYS)
    assert len(json.dumps(widest, separators=(",", ":"))) < 900
    with tempfile.TemporaryDirectory() as td:
        out = Path(td)
        c = module.Collector(module._selftest_args(out, "sp8", "split_play_8m",
                                                 expected_build="", duration=0))
        for event in (row, failure, dict(failure, requested_bytes=999)):
            module.ingest_telemetry_line(c, json.dumps(event))
        module.ingest_telemetry_line(c, json.dumps(dict(row, orphan=[True, 0])))
        assert c.sp8_diag.summary()["malformed"] == 1
        assert c.sp8_diag.summary()["records"] == 3
        assert c.sp8_diag.summary()["max"]["orphan_bytes"] == 192
        assert c.sp8_diag.summary()["overlay_last"]["sky_pages"] == 1020
        assert c.sp8_diag.summary()["overlay_max"]["private_frees"] == 10
        assert c.sp8_diag.summary()["first_failure"]["requested_bytes"] == 82176
        c.write_result()
        result = json.loads((out / "FAIL.json").read_text())
        assert result["sp8_diag"] == c.sp8_diag.summary()
        assert result["sp8_diag"]["graded"] is False
        assert len((out / "telemetry.ndjson").read_text().splitlines()) == 4
    print("PASS SP8 collector: raw retention, summary maxima, immutable first refusal, malformed diagnostic")


if __name__ == "__main__":
    main()
