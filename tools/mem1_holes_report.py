#!/usr/bin/env python3
"""MEM1HOLES read-out: which in-use MEM1 allocation sizes hold free holes open,
and how that changes over a run. Reads a run's telemetry.ndjson (or its
directory). Owner names come from the device's requested-size table mapped to
newlib dlmalloc chunk sizes; an unmatched size is printed as its byte count.
A name is a size match, not proof of identity: several owners can share a size.

Usage: mem1_holes_report.py <telemetry.ndjson | run dir> [--json]
"""
import json
import sys
from pathlib import Path

SIZE_NAMES = ("chunk_shell", "far_skin", "publication", "region_offsets",
              "region_occupied", "entity_section")


def chunk_bytes(request):
    """newlib request2size on PPC32: SIZE_SZ 4, 8-byte alignment, MINSIZE 16."""
    return max(16, (request + 4 + 7) & ~7)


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
        if isinstance(event, dict) and event.get("event") == "mem1_holes":
            rows.append(event)
    return rows


def namer(rows):
    names = {}
    for row in rows:
        for name, req in zip(SIZE_NAMES, row.get("sizes") or ()):
            if req:
                group = names.setdefault(chunk_bytes(req), [])
                if name not in group:
                    group.append(name)  # a shared size stays ambiguous: a/b
    names = {size: "/".join(group) for size, group in names.items()}
    return lambda size: ("%s(%d)" % (names[size], size)) if size in names else str(size)


def summarize(rows):
    valid = [r for r in rows if r.get("valid") == 1]
    name = namer(rows)
    out = {"rows": len(rows), "valid": len(valid),
           "skipped_max": max((r.get("skipped", 0) for r in rows), default=0),
           "walk_us_max": max((r.get("walk_us", 0) for r in rows), default=0),
           "partial_rows": sum(1 for r in valid if r.get("partial")),
           "minutes": [], "growth": {}, "below_top": [], "persistent_big": []}
    for r in valid:
        out["minutes"].append({
            "up_min": round(r["up_ms"] / 60000, 2), "used": r["used"][1],
            "holes": r["free"][1], "hole_count": r["free"][0], "top": r["top"][1],
            "below_top": [r["below_top"][0], name(r["below_top"][1])],
            "pin_above": [[name(s), n, b] for s, n, b in r.get("pin_above", [])[:3]],
            "owner_bytes": r.get("owner_bytes"),
            # C27: [pooled opens, fallbacks, live, peak live, slots]; None before C27.
            "filebuf": r.get("filebuf")})
        out["below_top"].append(r["below_top"][0])
    if len(valid) >= 2:
        first, last = valid[0], valid[-1]
        for side in ("pin_above", "pin_below"):
            a = {s: b for s, _, b in first.get(side, [])}
            z = {s: b for s, _, b in last.get(side, [])}
            # Only the top sizes are emitted: a size missing from either row is
            # unknown there, not zero, so it gets no growth figure.
            delta = sorted(((z[s] - a[s], s) for s in set(a) & set(z)), reverse=True)
            out["growth"][side] = [[name(s), d] for d, s in delta[:5]]
        seen = {}
        for r in valid:
            for addr, size, _below, _above in r.get("big", []):
                seen.setdefault(addr, [0, size])[0] += 1
        out["persistent_big"] = sorted(([addr, n, size] for addr, (n, size) in seen.items()),
                                       key=lambda e: (-e[1], -e[2]))[:6]
    out["below_top_changes"] = sum(1 for a, b in zip(out["below_top"], out["below_top"][1:])
                                   if a != b)
    return out


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    s = summarize(load(argv[1]))
    if "--json" in argv:
        print(json.dumps(s, indent=1))
        return 0
    print("mem1_holes rows %d valid %d partial %d skipped_max %d walk_us_max %d"
          % (s["rows"], s["valid"], s["partial_rows"], s["skipped_max"], s["walk_us_max"]))
    for m in s["minutes"]:
        print("  %6.2f min used %d holes %d (%d) top %d below_top %s pin_above %s"
              % (m["up_min"], m["used"], m["holes"], m["hole_count"], m["top"],
                 m["below_top"], m["pin_above"]))
    for side, rows in s["growth"].items():
        print("growth first->last %s: %s" % (side, rows))
    if s["minutes"] and s["minutes"][-1]["filebuf"] is not None:
        print("filebuf last [hits, fallback, live, peak, slots]: %s" % s["minutes"][-1]["filebuf"])
    print("below_top address changes: %d" % s["below_top_changes"])
    print("most persistent big holes [addr, rows seen, bytes]: %s" % s["persistent_big"])
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
