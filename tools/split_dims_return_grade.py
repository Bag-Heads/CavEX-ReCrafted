#!/usr/bin/env python3
"""split_dims_return_8m: post-run grader for the split-screen portal-refusal row
(merge/PORTAL-REFUSAL-1201.md, PORTAL-F1 / F2).

The row runs the EXISTING device profile split_dims_6m (guest first,
debug.split_dims_order=1) on a COPY of a real world and is graded twice:
the collector grades split_dims_6m as always, and this tool grades what the
portal-refusal fix is about -- every client capacity-admission decision of the
run (admit_diag rows, hw_telemetry_format_admit_diag) and the transfer
rollbacks in the heartbeat. It reads a finished run folder; it never talks to
the console, the card or the rig lock.

FAIL on (first one is the verdict, all are listed):
  * any admit_diag "reserve" whose result is not "ok" (the toast "Cannot open
    the other dimension now" is this refusal) -- the cause row is written whole
    into the verdict, with the MEM1 shortfall when it is no_mem1;
  * any heartbeat with a non-zero host/guest transfer rollback reason;
  * admit_diag rows lost on the device (its ring overflowed: "lost" > 0);
  * the flow the row exists for never happened (--flow, below): a run that
    never asked for the return cannot pass it;
  * OOM / spill counters above 0, or a live chunk-shell fallback;
  * Arena1 at same-direction NEW decisions falling on every trip by more
    than ARENA_TREND_TOLERANCE in total, over 3 or more trips after the first
    (fewer trips: recorded, "not_graded").

--flow order1 (default; runnable on today's .dol): P2 enters the Nether, P1
  follows, P2 returns to the Overworld nobody is looking at (the defective
  charge), P1 returns. Needs a "reserve" to dimension 0 on the NEW branch by a
  player whose partner is in the Nether.
--flow leave_rejoin (needs the leave/rejoin driver legs, not built yet): P2
  enters, P1 follows, P2 LEAVES (views_live 2 -> 1), P1 returns alone, P2
  rejoins (views_live 1 -> 2), both go and come back (host COMMITs >= 4).

Exit codes: 0 PASS, 1 FAIL, 2 usage / unreadable input.
"""
import argparse
import json
import sys
from pathlib import Path

NETHER, OVERWORLD = -1, 0
# newlib's malloc returns the top chunk to the arena only once it exceeds
# M_TRIM_THRESHOLD (128 KiB, never changed by CaveWii: no mallopt call), so
# two readings of SYS_GetArena1Size at the same heap state can differ by up to
# that much plus one sbrk page. On-disk real-Wii heap_probe rows: keep_kb
# never above 126 (215 runs, tmp/f2_heap_probe_min.tsv).
ARENA_TREND_TOLERANCE = 128 * 1024 + 4096
ARENA_TREND_MIN_TRIPS = 3
FLOWS = ("order1", "leave_rejoin")


def _int(v):
    return type(v) is int


def load_tape(path: Path):
    """(events, bad_line_count). A folder means its telemetry.ndjson."""
    if path.is_dir():
        path = path / "telemetry.ndjson"
    events, bad = [], 0
    with open(path, "rb") as f:
        for raw in f:
            raw = raw.strip()
            if not raw:
                continue
            try:
                ev = json.loads(raw.decode("utf-8", "replace"))
            except ValueError:
                bad += 1
                continue
            if isinstance(ev, dict):
                events.append(ev)
            else:
                bad += 1
    return events, bad


def shortfall_bytes(row):
    """Bytes missing at a no_mem1 decision, or None when a field is absent:
    margin + held (net) + charged - Arena1 (client_admission.c cap_fits)."""
    arena, margin = row.get("arena1_free_bytes"), row.get("margin_bytes")
    held = row.get("held1_net", row.get("held_mem1_bytes"))
    charged = row.get("charged_mem1_bytes", row.get("requested_bytes"))
    if not all(_int(v) for v in (arena, margin, held, charged)):
        return None
    return margin + held + charged - arena


def describe_admit(row):
    s = (f"admit_diag seq {row.get('seq')} request {row.get('request_id')}: "
         f"{row.get('actor')} dim {row.get('from_dim')} -> {row.get('to_dim')}, "
         f"branch {row.get('branch')}, result {row.get('result')}")
    if row.get("result") == "no_mem1":
        short = shortfall_bytes(row)
        s += (f"; Arena1 {row.get('arena1_free_bytes')} B, margin "
              f"{row.get('margin_bytes')} B, held "
              f"{row.get('held1_net', row.get('held_mem1_bytes'))} B, charged "
              f"{row.get('charged_mem1_bytes', row.get('requested_bytes'))} B"
              + (f": short by {short} B" if short is not None else ""))
    return s


class Grade:
    def __init__(self, flow):
        self.flow = flow
        self.failures = []  # (class, message, cause_row or None)

    def fail(self, klass, message, cause=None):
        self.failures.append({"class": klass, "message": message,
                              "cause_row": cause})


def _reserves(events):
    return [e for e in events if e.get("event") == "admit_diag"
            and e.get("op") == "reserve"]


def _heartbeats(events):
    return [e for e in events if e.get("event") == "heartbeat"]


def grade_admissions(g, events):
    rows = [e for e in events if e.get("event") == "admit_diag"]
    missing_lost = [e for e in rows if not _int(e.get("lost"))]
    if missing_lost:
        g.fail("missing_admit_lost",
               f"{len(missing_lost)} admit_diag row(s) missing integer 'lost' counter",
               missing_lost[0])
    lost_vals = [e.get("lost") for e in rows if _int(e.get("lost"))]
    if any(v < 0 for v in lost_vals):
        g.fail("invalid_admit_lost",
               f"negative admit_diag lost counter observed ({min(lost_vals)})")
    lost = max(lost_vals or [0])
    if lost > 0:
        g.fail("admit_rows_lost", f"the device dropped {lost} admit_diag "
               "row(s) (ring overflow): not every decision can be read")
    for row in _reserves(events):
        if row.get("result") != "ok":
            g.fail("admit_refused_" + str(row.get("result")),
                   "\"Cannot open the other dimension now\": "
                   + describe_admit(row), row)
    return rows


def grade_rollbacks(g, hbs):
    seen = {"host": False, "guest": False}
    for hb in hbs:
        for who in ("host", "guest"):
            reason = hb.get(who + "_rb_reason")
            if _int(reason):
                seen[who] = True
                if reason != 0:
                    g.fail("transfer_rolled_back",
                           f"{who} transfer rolled back at heartbeat tick "
                           f"{hb.get('tick')}: reason {reason}, request "
                           f"{hb.get(who + '_rb_id')}",
                           {k: hb.get(k) for k in ("event", "tick", "up_ms",
                            "host_rb_reason", "host_rb_id", "guest_rb_reason",
                            "guest_rb_id", "srv_dim_host", "srv_dim_guest",
                            "views_live", "mem1_free_kb")})
                    return
    if hbs:
        last = hbs[-1]
        missing = [who + "_rb_reason" for who in ("host", "guest")
                   if not seen[who] or not _int(last.get(who + "_rb_reason"))]
        if missing:
            g.fail("missing_rollback_telemetry",
                   "heartbeat rollback telemetry missing: " + ", ".join(missing))


def _partner_dim_at(hbs, up_ms, actor):
    """Server dimension of the OTHER player on the last heartbeat at or
    before up_ms (None: unknown)."""
    key = "srv_dim_guest" if actor == "host" else "srv_dim_host"
    best = None
    for hb in hbs:
        if _int(hb.get("up_ms")) and hb["up_ms"] <= up_ms and _int(hb.get(key)):
            best = hb
    return None if best is None else (best[key], best.get("views_live"))


def grade_flow(g, events, hbs):
    reserves = _reserves(events)
    if not hbs:
        g.fail("no_heartbeats", "the tape has no heartbeat rows")
        return {}
    info = {"reserves": len(reserves)}
    to_nether = [r for r in reserves if r.get("to_dim") == NETHER]
    if not to_nether:
        g.fail("return_flow_no_entry", "nobody asked to enter the Nether "
               "(no admit_diag reserve to dimension -1)")
    # The decision the row exists for: a reserve to the Overworld on the NEW
    # branch (d81ec23d7 charges it as a brand-new world; F1 credits what the
    # resident world holds -- same branch name, smaller charge).
    returns = [r for r in reserves if r.get("to_dim") == OVERWORLD
               and r.get("branch") == "new"]
    info["unviewed_returns"] = len(returns)
    if g.flow == "order1":
        hit = None
        for r in returns:
            partner = (_partner_dim_at(hbs, r["up_ms"], r.get("actor"))
                       if _int(r.get("up_ms")) else None)
            if partner and partner[0] == NETHER:
                hit = r
                break
        if hit is None:
            g.fail("return_not_exercised", "no player asked to return to an "
                   "Overworld nobody was looking at while the partner was in "
                   "the Nether (no admit_diag reserve to dimension 0 on the "
                   "NEW branch): the run did not reach the case under test")
        else:
            info["return_row"] = {k: hit.get(k) for k in (
                "seq", "request_id", "actor", "result", "arena1_free_bytes",
                "requested_bytes", "charged_mem1_bytes",
                "shell_credit_bytes", "held1_net")}
        return info
    # leave_rejoin
    left = rejoined = host_home_alone = None
    host_in_nether = False
    for i, hb in enumerate(hbs):
        live, s0 = hb.get("views_live"), hb.get("srv_dim_host")
        if s0 == NETHER:
            host_in_nether = True
        if left is None and host_in_nether and live == 1 and s0 == NETHER:
            left = i
        if (left is not None and host_home_alone is None and live == 1
                and s0 == OVERWORLD):
            host_home_alone = i
        if host_home_alone is not None and rejoined is None and live == 2:
            rejoined = i
    info.update(left_row=left, host_home_alone_row=host_home_alone,
                rejoined_row=rejoined)
    if left is None:
        g.fail("leave_not_seen", "P2 never left while P1 was in the Nether "
               "(views_live never 1 with the host body in dimension -1)")
    elif host_home_alone is None:
        g.fail("return_not_exercised", "P1 never came back to the Overworld "
               "alone after P2 left (the 2026-12-01 tape's refused trip)")
    elif not any(r.get("actor") == "host" for r in returns):
        g.fail("return_not_exercised", "P1 came home without an admit_diag "
               "reserve to dimension 0 on the NEW branch")
    elif rejoined is None:
        g.fail("rejoin_not_seen", "P2 never rejoined after P1 came home")
    else:
        commits = max([hb.get("host_commits") for hb in hbs
                       if _int(hb.get("host_commits"))] or [0])
        last = hbs[-1]
        info["host_commits"] = commits
        if commits < 4:
            g.fail("second_trip_missing", f"host COMMITs {commits}; the "
                   "second out-and-back after the rejoin needs 4")
        elif (last.get("srv_dim_host") != OVERWORLD
              or last.get("srv_dim_guest") != OVERWORLD):
            g.fail("not_home_at_end", "both players are not back in the "
                   f"Overworld on the last heartbeat (host "
                   f"{last.get('srv_dim_host')}, guest "
                   f"{last.get('srv_dim_guest')})")
    return info


def grade_memory(g, events, hbs):
    info = {}
    for key in ("oom", "spill"):
        vals = [hb[key] for hb in hbs if _int(hb.get(key))]
        info["max_" + key] = max(vals) if vals else None
        if vals and max(vals) > 0:
            g.fail("memory_" + key, f"heartbeat {key} counter reached "
                   f"{max(vals)} (must stay 0)")
        if vals and min(vals) < 0:
            g.fail("invalid_memory_" + key,
                   f"heartbeat {key} counter had negative value {min(vals)}")
        if hbs and (not vals or not _int(hbs[-1].get(key))):
            g.fail("missing_memory_" + key,
                   f"heartbeat {key} counter absent from heartbeats")
    fallback = 0
    shell_seen = False
    shell_neg = False
    for e in events:
        pool = (e.get("shell_pool") if e.get("event") == "admit_diag"
                else e.get("shell") if e.get("event") == "mem1_holes" else None)
        if isinstance(pool, list) and len(pool) == 4 and _int(pool[3]):
            shell_seen = True
            if pool[3] < 0:
                shell_neg = True
            else:
                fallback = max(fallback, pool[3])
    info["shell_fallback_max"] = fallback if shell_seen else None
    if (hbs or events) and not shell_seen:
        g.fail("missing_shell_pool_telemetry",
               "no admit_diag shell_pool or mem1_holes shell row present")
    if shell_neg:
        g.fail("invalid_shell_pool",
               "negative shell_pool fallback counter observed")
    if fallback > 0:
        g.fail("shell_fallback", f"{fallback} chunk shell(s) came from plain "
               "malloc instead of the slab pool (must stay 0)")
    return info


def grade_arena_trend(g, events):
    """Arena1 at NEW-branch decisions, per destination dimension."""
    out = {}
    for dim, name in ((NETHER, "to_nether"), (OVERWORLD, "to_overworld")):
        vals = [r["arena1_free_bytes"] for r in _reserves(events)
                if r.get("to_dim") == dim and r.get("branch") == "new"
                and r.get("budget") == "read"
                and _int(r.get("arena1_free_bytes"))]
        # The first NEW decision in a direction is read BEFORE that world's
        # shell slabs and tables are allocated for the first time (slabs are
        # never freed during play), so the trend starts at the second one.
        later = vals[1:]
        entry = {"arena1_bytes": vals,
                 "graded": len(later) >= ARENA_TREND_MIN_TRIPS}
        if entry["graded"]:
            entry["drop_bytes"] = later[0] - later[-1]
            falling = all(y < x for x, y in zip(later, later[1:]))
            if falling and later[0] - later[-1] > ARENA_TREND_TOLERANCE:
                g.fail("arena1_trending_down", f"Arena1 at the {name} NEW "
                       f"decisions fell on every trip after the first, "
                       f"{later[0]} -> {later[-1]} B over {len(later)} trips "
                       f"(tolerance {ARENA_TREND_TOLERANCE} B)")
        else:
            entry["note"] = (f"not_graded: {len(later)} trip(s) after the "
                             f"first, need {ARENA_TREND_MIN_TRIPS}")
        out[name] = entry
    return out


def identity(hbs):
    return {"run_id": sorted({str(h.get("run_id")) for h in hbs}),
            "profile": sorted({str(h.get("profile")) for h in hbs}),
            "build_id": sorted({str(h.get("build_id")) for h in hbs})}


def grade(events, bad_lines, flow):
    g = Grade(flow)
    hbs = _heartbeats(events)
    ident = identity(hbs)
    if len(ident["build_id"]) > 1 or len(ident["run_id"]) > 1:
        g.fail("mixed_run", f"more than one run or build on the tape: {ident}")
    admits = grade_admissions(g, events)
    grade_rollbacks(g, hbs)
    flow_info = grade_flow(g, events, hbs)
    mem_info = grade_memory(g, events, hbs)
    trend = grade_arena_trend(g, events)
    if bad_lines:
        g.fail("torn_telemetry_lines",
               f"tape contained {bad_lines} torn/unparseable NDJSON line(s)")
    first = g.failures[0] if g.failures else None

    def split(to_dim):
        rows = [r for r in _reserves(events) if r.get("to_dim") == to_dim
                and r.get("branch") == "new"]
        if not rows:
            return "not_exercised"
        bad = [r for r in rows if r.get("result") != "ok"]
        return ("refused_" + str(bad[0].get("result")) if bad else "ok")
    return {
        "row": "split_dims_return_8m", "flow": flow,
        # The two halves of the fix, read separately so one build can be
        # judged on each: F1 = NEW-branch returns to the Overworld (the
        # resident world), F2 = NEW-branch entries into the Nether. The row
        # verdict below stays strict: any refusal fails it.
        "f1_return_decisions": split(OVERWORLD),
        "f2_entry_decisions": split(NETHER),
        "status": "FAIL" if first else "PASS",
        "failure_class": first["class"] if first else None,
        "reason": first["message"] if first else "every admission ok, the "
                  "return flow ran, no rollback, no OOM/spill/shell fallback",
        "cause_row": first["cause_row"] if first else None,
        "failures": g.failures, "identity": ident,
        "heartbeats": len(hbs), "admit_diag_rows": len(admits),
        "bad_lines": bad_lines,
        "admissions": [{k: r.get(k) for k in (
            "seq", "up_ms", "request_id", "op", "actor", "from_dim", "to_dim",
            "branch", "result", "arena1_free_bytes", "requested_bytes",
            "charged_mem1_bytes", "shell_credit_bytes", "held1_net",
            "heap_ford_bytes", "heap_top_bytes", "shell_pool",
            "shell_credit_guard")} for r in admits],
        "flow_evidence": flow_info, "memory": mem_info, "arena1_trend": trend,
    }


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("run", help="run folder (with telemetry.ndjson) or a tape")
    ap.add_argument("--flow", choices=FLOWS, default="order1")
    ap.add_argument("--out", help="folder for the verdict (default: the run "
                    "folder; with --dry nothing is written)")
    ap.add_argument("--dry", action="store_true",
                    help="parse and grade, print the verdict, write nothing")
    args = ap.parse_args(argv)
    src = Path(args.run)
    try:
        events, bad = load_tape(src)
    except OSError as e:
        print(f"split_dims_return_grade: cannot read {src}: {e}", file=sys.stderr)
        return 2
    result = grade(events, bad, args.flow)
    text = json.dumps(result, indent=1, sort_keys=True)
    ok = result["status"] == "PASS"
    if not args.dry:
        out = Path(args.out) if args.out else (src if src.is_dir() else src.parent)
        out.mkdir(parents=True, exist_ok=True)
        name = "RETURN-PASS.json" if ok else "RETURN-FAIL.json"
        for stale in ("RETURN-PASS.json", "RETURN-FAIL.json"):
            if stale != name and (out / stale).exists():
                (out / stale).unlink()
        (out / name).write_text(text + "\n", encoding="utf-8")
    line = f"{result['row']} {result['status']}"
    line += (f" [{result['failure_class']}] {result['reason']}" if not ok
             else f": {result['reason']}")
    print(line)
    if args.dry:
        print(text)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
