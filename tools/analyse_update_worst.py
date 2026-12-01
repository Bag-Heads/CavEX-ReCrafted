#!/usr/bin/env python3
"""Analyse SDSTALL update_worst NDJSON (independent of heartbeat).

Each row is ONE worst update from a server completion window of at least 1s.
Windows may exceed 1s during a stall. Exclusive spans partition elapsed time;
per-chunk costs overlap those spans and provider costs can nest. Never add
those costs to the exclusive partition. window_costs describe ALL updates in
that window, with bucket upper-bound p99 (not an exact percentile). Slack is
max(0, nominal 50ms deadline - update elapsed), not pacer catch-up entitlement.
IO-wait includes barrier-call/lock overhead; fsync includes its fflush. Worker
IO time is not charged to the server; its foreground wait is. Missing window
sequences expose overwritten/unsent snapshots; they cannot be reconstructed.
"""
import argparse
import csv
import json
from pathlib import Path

SPANS = ("residual", "checkpoint", "light_trial", "save_loop", "region_sync",
         "batch_end", "epilogue", "io_wait", "region_close", "fsync")
REASONS = {0: "none", 1: "portal", 2: "death", 3: "unload", 4: "guest", 5: "other"}

def analyse(events):
    rows, costs, windows = [], [], []
    seen, last = set(), {}
    for e in events:
        if e.get("event") != "update_worst":
            continue
        if e.get("v") != 1:
            raise ValueError("unsupported update_worst version")
        run = (e.get("run_id", ""), e.get("build_id", ""))
        key = (*run, e["window_seq"])
        if key in seen:
            continue  # receiver retransmission of the same immutable window
        seen.add(key)
        spans = e["exclusive_us"]
        if set(spans) != set(SPANS) or any(v < 0 for v in spans.values()):
            raise ValueError("invalid exclusive span set")
        if sum(spans.values()) != e["elapsed_us"]:
            raise ValueError("exclusive partition does not equal elapsed_us")
        elapsed, deadline = e["elapsed_us"], e["deadline_us"]
        if e["slack_us"] != max(0, deadline - elapsed) or e["overrun_us"] != max(0, elapsed - deadline):
            raise ValueError("tail slack/overrun does not match elapsed/deadline")
        seq = e["window_seq"]
        gap = ((seq - last[run] - 1) & 0xffffffff) if run in last else 0
        if gap > 0x7fffffff:
            raise ValueError("out-of-order window sequence")
        last[run] = seq
        row = {k: e[k] for k in ("run_id", "build_id", "up_ms", "window_seq", "window_us",
               "updates", "update_seq", "elapsed_us", "deadline_us", "slack_us", "overrun_us",
               "host_start_dim", "host_end_dim", "phase_start", "phase_end")}
        row.update(reason=REASONS.get(e["reason"], "unknown"), missing_windows=gap)
        row.update({k + "_us": spans[k] for k in SPANS})
        rows.append(row)
        for c in e["costs"]:
            if c["c"] <= 0 or c["sum_us"] < c["max_us"]:
                raise ValueError("invalid per-update cost")
            costs.append(dict(run_id=e["run_id"], window_seq=seq, update_seq=e["update_seq"], **c))
        for c in e["window_costs"]:
            windows.append(dict(run_id=e["run_id"], window_seq=seq, **c))
    return rows, costs, windows

def read_events(paths):
    for path in paths:
        for number, line in enumerate(Path(path).read_text(encoding="utf-8-sig").splitlines(), 1):
            try:
                e = json.loads(line)
            except json.JSONDecodeError:
                continue  # mixed serial/collector diagnostics are not events
            if isinstance(e, dict):
                yield e

def write_csv(path, rows):
    if not rows:
        return
    with path.open("w", newline="", encoding="utf-8") as f:
        writer = csv.DictWriter(f, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("ndjson", nargs="+", type=Path)
    p.add_argument("--out", type=Path, help="directory for worst.csv, costs.csv, windows.csv")
    a = p.parse_args()
    rows, costs, windows = analyse(read_events(a.ndjson))
    print(f"Completed windows: {len(rows)}; missing between received windows: {sum(r['missing_windows'] for r in rows)}")
    for r in sorted(rows, key=lambda r: r["elapsed_us"], reverse=True)[:10]:
        winner = max(SPANS, key=lambda s: r[s + "_us"])
        print(f"{r['run_id']} window={r['window_seq']} update={r['update_seq']} "
              f"elapsed={r['elapsed_us']/1000:.3f}ms largest={winner}:{r[winner+'_us']/1000:.3f}ms "
              f"host={r['host_start_dim']}->{r['host_end_dim']} reason={r['reason']} "
              f"slack={r['slack_us']}us overrun={r['overrun_us']}us")
    print("Costs overlap spans; provider calls may nest. Window p99 values are bucket upper bounds.")
    if a.out:
        a.out.mkdir(parents=True, exist_ok=True)
        for name, data in [("worst", rows), ("costs", costs), ("windows", windows)]:
            write_csv(a.out / (name + ".csv"), data)
    return 0 if rows else 1

if __name__ == "__main__":
    raise SystemExit(main())
