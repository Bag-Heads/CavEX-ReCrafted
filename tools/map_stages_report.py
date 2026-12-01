#!/usr/bin/env python3
"""HELD-MAP-3 map_stages read-out (diagnostic, never a gate).

Every held-map unit's wall time per provider stage (terrain, terrain_light,
load_disk, load_miss, each populate transaction, save, light_drain, other)
and the rest of its server update (before = update start to unit start,
tail = unit end to update end) arrive folded into map_stages rows. This
prints, per run, the decision number of ASTRA-HELDMAP-PLAN section 4: the
largest indivisible stage and the largest tail, against the deadline minus
the elapsed time at the unit's slot.

Usage: map_stages_report.py <telemetry.ndjson | run dir> [...] [--json]
"""
import json
import sys
from pathlib import Path


def load(path):
    path = Path(path)
    if path.is_dir():
        path = path / "telemetry.ndjson"
    rows = []
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        try:
            event = json.loads(line)
        except ValueError:
            continue
        if isinstance(event, dict) and event.get("event") == "map_stages":
            rows.append(event)
    return rows


def summarize(rows):
    out = {"rows": len(rows), "units": 0, "lost_stages": 0, "unended": 0, "seq_gaps": 0,
           "deadline_us": 0, "stage_max_us": {}, "stage_n": {},
           "largest_stage": None, "largest_stage_us": 0,
           "tail_max_us": 0, "before_max_us": 0, "update_max_us": 0,
           "worst": None}
    last_seq = None
    for r in rows:
        seq = r.get("seq")
        if last_seq is not None and isinstance(seq, int) and seq != last_seq + 1:
            out["seq_gaps"] += 1  # a row the collector never journaled
        last_seq = seq if isinstance(seq, int) else last_seq
        out["units"] += r.get("units", 0)
        out["lost_stages"] += r.get("lost_stages", 0)
        out["unended"] += r.get("unended", 0)
        out["deadline_us"] = r.get("deadline_us", out["deadline_us"])
        for name, pair in (r.get("stage") or {}).items():
            n, mx = (pair + [0, 0])[:2] if isinstance(pair, list) else (0, 0)
            out["stage_n"][name] = out["stage_n"].get(name, 0) + n
            if mx > out["stage_max_us"].get(name, 0):
                out["stage_max_us"][name] = mx
            if name != "other" and mx > out["largest_stage_us"]:
                out["largest_stage_us"], out["largest_stage"] = mx, name
        for key in ("tail_max_us", "before_max_us", "update_max_us"):
            out[key] = max(out[key], r.get(key, 0))
        w = r.get("worst")
        if isinstance(w, dict) and (out["worst"] is None
                                    or w.get("update_us", 0) >= out["worst"].get("update_us", 0)):
            out["worst"] = w
    d = out["deadline_us"] or 100000
    # The plan's number: does the largest indivisible stage plus the largest
    # tail fit what the deadline leaves after the elapsed time at the slot?
    out["fits_after_us"] = d - out["largest_stage_us"] - out["tail_max_us"]
    return out


def main(argv):
    args = [a for a in argv[1:] if not a.startswith("--")]
    if not args:
        print(__doc__.strip())
        return 2
    for arg in args:
        s = summarize(load(arg))
        if "--json" in argv:
            print(json.dumps(s, indent=1, sort_keys=True))
            continue
        print("%s: map_stages rows %d units %d lost_stages %d unended %d seq_gaps %d"
              % (arg, s["rows"], s["units"], s["lost_stages"], s["unended"], s["seq_gaps"]))
        print("  largest indivisible stage %s %d us; largest tail %d us; largest before %d us; "
              "worst update %d us; deadline %d us; a unit fits only at elapsed <= %d us"
              % (s["largest_stage"], s["largest_stage_us"], s["tail_max_us"], s["before_max_us"],
                 s["update_max_us"], s["deadline_us"], s["fits_after_us"]))
        print("  per stage [count, max_us]: " + ", ".join(
            "%s [%d, %d]" % (k, s["stage_n"][k], s["stage_max_us"].get(k, 0)) for k in sorted(s["stage_n"])))
        if s["worst"]:
            w = s["worst"]
            print("  worst update: (%s,%s) dim %s kind %s before %s + unit %s + tail %s = update %s us; stages %s"
                  % (w.get("x"), w.get("z"), w.get("dim"), w.get("kind"), w.get("before_us"), w.get("unit_us"),
                     w.get("tail_us"), w.get("update_us"), w.get("stages")))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
