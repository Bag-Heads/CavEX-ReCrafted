#!/usr/bin/env python3
"""split_dims_return_8m grader (tools/split_dims_return_grade.py), offline.

The base tape is a thinned REAL Wii run (r5_b16_gap_dims1, build
baf7134_11.27, split_dims_6m guest first on the superflat rig world): every
admit_diag / heap_probe / mem1_holes row whole, heartbeats cut to the fields
the grader reads. Each case below edits that tape the way the build under test
would have written it, so the parser is proven on rows the console really
sent.
"""
import copy
import json
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import split_dims_return_grade as g  # noqa: E402

FIXTURE = ROOT / "tests/fixtures/portal_return/r5_b16_gap_dims1.thin.ndjson"
BASE, BAD = g.load_tape(FIXTURE)
# 2026-12-01 hands-on tape (PORTAL-REFUSAL-1201.md 2.2): need 1,258,376 B,
# full shell credit 755,712 B, charged 502,664 B, margin 4 MiB, Arena1 inside
# 4,666,163..4,696,967 B.
TAPE_ARENA, TAPE_CHARGED, TAPE_CREDIT = 4690000, 502664, 755712
checks = 0


def ok(cond, what):
    global checks
    checks += 1
    if not cond:
        print(f"FAIL {what}")
        sys.exit(1)
    print(f"ok {what}")


def tape():
    return copy.deepcopy(BASE)


def reserves(events):
    return [e for e in events if e.get("event") == "admit_diag"
            and e.get("op") == "reserve"]


def return_row(events):
    """The guest's reserve back to the Overworld the host had left."""
    rows = [r for r in reserves(events) if r["to_dim"] == 0
            and r["branch"] == "new"]
    assert len(rows) == 1 and rows[0]["actor"] == "guest", rows
    return rows[0]


def refuse_like_d81(events):
    """What d81ec23d7 writes for that decision on the real world."""
    row = return_row(events)
    row.update(result="no_mem1", reason=5, ticket=0,
               arena1_free_bytes=TAPE_ARENA, shell_credit_bytes=TAPE_CREDIT,
               charged_mem1_bytes=TAPE_CHARGED)
    cut = row["up_ms"]
    out = []
    for e in events:  # the refused player stays where it was; no later trips
        if e.get("event") == "admit_diag" and e["up_ms"] > cut:
            continue
        if e.get("event") == "heartbeat" and e["up_ms"] > cut:
            e["srv_dim_guest"] = e["dim_v1"] = -1
        out.append(e)
    return out


# ---- the real tape ----------------------------------------------------
ok(BAD == 0 and len(reserves(BASE)) == 5, "real tape parses: 5 reserve decisions, 0 bad lines")
v = g.grade(tape(), 0, "order1")
ok(v["status"] == "PASS" and v["failure_class"] is None, "real order-1 run with every admission ok: PASS")
ok(v["flow_evidence"]["return_row"]["actor"] == "guest"
   and v["flow_evidence"]["return_row"]["charged_mem1_bytes"] == 585608,
   "the unviewed-Overworld return is found (guest, charged 585,608 B)")
ok(v["identity"]["profile"] == ["split_dims_6m"]
   and v["identity"]["build_id"] == ["baf7134_11.27"], "identity read from the heartbeats")
ok(v["memory"] == {"max_oom": 0, "max_spill": 0, "shell_fallback_max": 0}, "memory counters read")
ok(not v["arena1_trend"]["to_nether"]["graded"]
   and "not_graded" in v["arena1_trend"]["to_nether"]["note"]
   and v["arena1_trend"]["to_nether"]["arena1_bytes"] == [5529600, 5038080],
   "Arena1 trend with 2 trips is recorded, not graded")

# ---- d81ec23d7 on the real world: must FAIL, cause row named -----------
v = g.grade(refuse_like_d81(tape()), 0, "order1")
ok(v["status"] == "FAIL" and v["failure_class"] == "admit_refused_no_mem1",
   "d81ec23d7-shaped refusal: FAIL admit_refused_no_mem1")
ok(v["cause_row"]["event"] == "admit_diag" and v["cause_row"]["seq"] == 3
   and v["cause_row"]["result"] == "no_mem1", "the verdict carries the whole cause row")
short = 4194304 + 0 + TAPE_CHARGED - TAPE_ARENA
ok(short == 6968 and f"short by {short} B" in v["reason"]
   and "Cannot open the other dimension now" in v["reason"],
   "the reason names the toast and the shortfall (6,968 B)")
ok(g.shortfall_bytes(v["cause_row"]) == short, "shortfall = margin + held + charged - Arena1")

# ---- F1 on the same world and the same Arena1: must PASS ---------------
t = tape()
row = return_row(t)
row.update(arena1_free_bytes=TAPE_ARENA, shell_credit_bytes=TAPE_CREDIT + 400000,
           charged_mem1_bytes=TAPE_CHARGED - 400000)
v = g.grade(t, 0, "order1")
ok(v["status"] == "PASS", "F1-shaped decision (resident tables credited, result ok) at the tape's Arena1: PASS")

ok(v["f1_return_decisions"] == "ok" and v["f2_entry_decisions"] == "ok", "F1 and F2 halves are reported apart (both ok)")
v = g.grade(refuse_like_d81(tape()), 0, "order1")
ok(v["f1_return_decisions"] == "refused_no_mem1" and v["f2_entry_decisions"] == "ok",
   "d81ec23d7 shape: the F1 half is refused, the F2 half is ok")
t = tape()
last_entry = reserves(t)[-1]  # the guest's second entry (the Nether was released in between)
last_entry.update(result="no_mem1", arena1_free_bytes=TAPE_ARENA)
v = g.grade(t, 0, "order1")
ok(v["status"] == "FAIL" and v["failure_class"] == "admit_refused_no_mem1"
   and v["cause_row"]["to_dim"] == -1 and v["cause_row"]["seq"] == 5
   and v["f1_return_decisions"] == "ok" and v["f2_entry_decisions"] == "refused_no_mem1",
   "F1-only build shape: the return is ok, a refused re-entry (F2) still fails the row and is named")
v = g.grade([e for e in tape() if e.get("event") != "admit_diag"], 0, "order1")
ok(v["f1_return_decisions"] == "not_exercised" and v["f2_entry_decisions"] == "not_exercised",
   "no decisions: both halves not_exercised")

# ---- a run that never reached the case cannot pass ----------------------
t = [e for e in tape() if not (e.get("event") == "admit_diag" and e["to_dim"] == 0
                               and e["branch"] == "new")]
v = g.grade(t, 0, "order1")
ok(v["status"] == "FAIL" and v["failure_class"] == "return_not_exercised",
   "no unviewed return on the tape: FAIL return_not_exercised")
t = tape()
for e in t:  # the partner was NOT in the Nether (a host-first run's share)
    if e.get("event") == "heartbeat":
        e["srv_dim_host"] = 0
v = g.grade(t, 0, "order1")
ok(v["failure_class"] == "return_not_exercised", "return with the partner in the Overworld does not count")
t = [e for e in tape() if e.get("event") != "admit_diag"]
v = g.grade(t, 0, "order1")
ok(v["failure_class"] == "return_flow_no_entry", "no Nether entry at all: FAIL return_flow_no_entry")
v = g.grade([e for e in tape() if e.get("event") != "heartbeat"], 0, "order1")
ok(v["status"] == "FAIL" and any(f["class"] == "no_heartbeats" for f in v["failures"]),
   "a tape without heartbeats fails")

# ---- other refusals, rollbacks, lost rows, memory -----------------------
for result in ("no_mem2", "no_context", "busy", "bad_slot", "disabled"):
    t = tape()
    reserves(t)[0]["result"] = result
    v = g.grade(t, 0, "order1")
    ok(v["failure_class"] == "admit_refused_" + result and v["cause_row"]["seq"] == 1,
       f"first-entry refusal {result}: FAIL, cause row seq 1")
t = tape()
hbs = [e for e in t if e.get("event") == "heartbeat"]
hbs[40].update(host_rb_reason=7, host_rb_id=2)
v = g.grade(t, 0, "order1")
ok(v["failure_class"] == "transfer_rolled_back" and v["cause_row"]["host_rb_reason"] == 7
   and v["cause_row"]["tick"] == hbs[40]["tick"], "a rolled-back transfer fails and names its heartbeat")
t = tape()
reserves(t)[-1]["lost"] = 2
ok(g.grade(t, 0, "order1")["failure_class"] == "admit_rows_lost", "lost admit_diag rows fail")
for key in ("oom", "spill"):
    t = tape()
    [e for e in t if e.get("event") == "heartbeat"][-1][key] = 1
    ok(g.grade(t, 0, "order1")["failure_class"] == "memory_" + key, f"{key} above 0 fails")
t = tape()
reserves(t)[0]["shell_pool"][3] = 4
ok(g.grade(t, 0, "order1")["failure_class"] == "shell_fallback", "a live shell fallback fails")
t = tape()
[e for e in t if e.get("event") == "heartbeat"][-1]["build_id"] = "other_12.02"
ok(g.grade(t, 0, "order1")["failure_class"] == "mixed_run", "two build ids on one tape fail")


def add_entries(events, arenas):
    """Extra guest NEW entries to the Nether after the last heartbeat."""
    last = max(e["up_ms"] for e in events if "up_ms" in e)
    proto = reserves(events)[-1]
    for i, arena in enumerate(arenas):
        r = copy.deepcopy(proto)
        r.update(seq=10 + i, request_id=10 + i, up_ms=last + 1000 * (i + 1),
                 arena1_free_bytes=arena)
        events.append(r)
    return events


second = reserves(BASE)[-1]["arena1_free_bytes"]  # 5,038,080 B
v = g.grade(add_entries(tape(), [second - 100000, second - 200000]), 0, "order1")
ok(v["failure_class"] == "arena1_trending_down" and "5038080 -> 4838080" in v["reason"],
   "Arena1 falling on each of 3 entries after the first by more than the tolerance fails")
v = g.grade(add_entries(tape(), [second - 60000, second - 120000]), 0, "order1")
ok(v["status"] == "PASS" and v["arena1_trend"]["to_nether"]["graded"]
   and v["arena1_trend"]["to_nether"]["drop_bytes"] == 120000,
   "the same fall inside the tolerance: graded, PASS")
v = g.grade(add_entries(tape(), [second - 300000, second - 250000]), 0, "order1")
ok(v["status"] == "PASS", "a drop that comes back is not a trend: PASS")
ok(not g.grade(add_entries(tape(), [second - 300000]), 0, "order1")["arena1_trend"]["to_nether"]["graded"],
   "the first entry's own cost (5,529,600 -> 5,038,080 B on the real tape) is never counted as a trend")
ok(g.ARENA_TREND_TOLERANCE == 128 * 1024 + 4096, "trend tolerance is the written one (trim threshold + one page)")

# ---- flow leave_rejoin (driver legs not built yet; grader ready) --------
ID = dict(run_id="t", profile="split_dims_6m", build_id="x")


def hb(i, host, guest, live, commits):
    return dict(ID, event="heartbeat", tick=i, up_ms=1000 * i, srv_dim_host=host,
                srv_dim_guest=guest, views_live=live, host_commits=commits,
                host_rb_reason=0, guest_rb_reason=0, oom=0, spill=0)


def adm(seq, up, actor, frm, to, branch="new", result="ok", arena=4690000, charged=502664):
    return dict(event="admit_diag", v=4, seq=seq, lost=0, request_id=seq, op="reserve",
                actor=actor, from_dim=frm, to_dim=to, branch=branch, result=result,
                up_ms=up, budget="read", arena1_free_bytes=arena, margin_bytes=4194304,
                requested_bytes=1258376, charged_mem1_bytes=charged, held1_net=0,
                heap_ford_bytes=200000, heap_top_bytes=3000, shell_pool=[41, 648, 664, 0])


def leave_rejoin(refused):
    ev, i = [], 0

    def beats(n, host, guest, live, commits):
        nonlocal i
        for _ in range(n):
            ev.append(hb(i, host, guest, live, commits))
            i += 1
    beats(5, 0, 0, 2, 0)
    ev.append(adm(1, 1000 * i, "guest", 0, -1, arena=5600000, charged=1249160))
    beats(5, 0, -1, 2, 0)
    ev.append(adm(2, 1000 * i, "host", 0, -1, branch="share_resident"))
    beats(5, -1, -1, 2, 1)
    beats(5, -1, -128, 1, 1)                       # P2 left
    ev.append(adm(3, 1000 * i, "host", -1, 0, result="no_mem1" if refused else "ok",
                  charged=TAPE_CHARGED if refused else 102664))
    if refused:
        beats(20, -1, -128, 1, 1)                  # P1 is stuck in the Nether
        return ev
    beats(5, 0, -128, 1, 2)                        # P1 home alone
    beats(5, 0, 0, 2, 2)                           # P2 rejoined
    ev.append(adm(4, 1000 * i, "guest", 0, -1))
    beats(3, 0, -1, 2, 2)
    ev.append(adm(5, 1000 * i, "host", 0, -1, branch="share_resident"))
    beats(3, -1, -1, 2, 3)
    ev.append(adm(6, 1000 * i, "guest", -1, 0))
    beats(3, -1, 0, 2, 3)
    ev.append(adm(7, 1000 * i, "host", -1, 0, branch="share_resident"))
    beats(5, 0, 0, 2, 4)
    return ev


v = g.grade(leave_rejoin(False), 0, "leave_rejoin")
ok(v["status"] == "PASS" and v["flow_evidence"]["host_commits"] == 4,
   "leave_rejoin: P2 leaves, P1 returns alone, P2 rejoins, both go and come back: PASS")
v = g.grade(leave_rejoin(True), 0, "leave_rejoin")
ok(v["failure_class"] == "admit_refused_no_mem1" and v["cause_row"]["actor"] == "host"
   and "short by 6968 B" in v["reason"]
   and any(f["class"] == "return_not_exercised" for f in v["failures"]),
   "leave_rejoin on d81ec23d7 (the 12-01 tape): FAIL no_mem1, P1 never home")
t = [e for e in leave_rejoin(False) if not (e.get("event") == "heartbeat" and e["views_live"] == 1)]
ok(g.grade(t, 0, "leave_rejoin")["failure_class"] == "leave_not_seen", "leave_rejoin without a leave fails")
t = leave_rejoin(False)
cut = next(k for k, e in enumerate(t) if e.get("seq") == 4)
ok(g.grade(t[:cut], 0, "leave_rejoin")["failure_class"] == "second_trip_missing",
   "leave_rejoin without the second out-and-back fails")
ok(g.grade(t[:cut - 5], 0, "leave_rejoin")["failure_class"] == "rejoin_not_seen",
   "leave_rejoin without the rejoin fails")

# ---- command line -------------------------------------------------------
with tempfile.TemporaryDirectory() as td:
    td = Path(td)
    run = td / "run"
    run.mkdir()
    (run / "telemetry.ndjson").write_text(
        "".join(json.dumps(e) + "\n" for e in refuse_like_d81(tape())) + "{torn", encoding="utf-8")
    ok(g.main([str(run), "--dry"]) == 1 and not list(run.glob("RETURN-*")), "--dry grades and writes nothing")
    ok(g.main([str(run)]) == 1 and (run / "RETURN-FAIL.json").exists(), "FAIL writes RETURN-FAIL.json, exit 1")
    j = json.loads((run / "RETURN-FAIL.json").read_text(encoding="utf-8"))
    ok(j["bad_lines"] == 1 and j["cause_row"]["result"] == "no_mem1", "a torn last line is counted, the cause row is in the file")
    (run / "telemetry.ndjson").write_text("".join(json.dumps(e) + "\n" for e in tape()), encoding="utf-8")
    ok(g.main([str(run)]) == 0 and (run / "RETURN-PASS.json").exists()
       and not (run / "RETURN-FAIL.json").exists(), "PASS writes RETURN-PASS.json and removes the stale FAIL")
    ok(g.main([str(td / "missing")]) == 2, "an unreadable run is exit 2, not a verdict")

# ---- audit 2026-12-04 §2: missing required fields & torn rows must FAIL ----
v = g.grade(tape(), 1, "order1")
ok(v["status"] == "FAIL" and v["failure_class"] == "torn_telemetry_lines",
   "torn NDJSON lines on an otherwise clean tape FAIL torn_telemetry_lines")

t = tape()
for e in t:
    if e.get("event") == "heartbeat":
        e.pop("host_rb_reason", None)
v = g.grade(t, 0, "order1")
ok(v["status"] == "FAIL" and v["failure_class"] == "missing_rollback_telemetry",
   "absent host_rb_reason across all heartbeats FAILS instead of claiming no rollback")

for key in ("oom", "spill"):
    t = tape()
    for e in t:
        if e.get("event") == "heartbeat":
            e.pop(key, None)
    v = g.grade(t, 0, "order1")
    ok(v["status"] == "FAIL" and v["failure_class"] == f"missing_memory_{key}",
       f"absent {key} across all heartbeats FAILS instead of claiming no {key}")

t = tape()
for e in t:
    e.pop("shell_pool", None)
    e.pop("shell", None)
v = g.grade(t, 0, "order1")
ok(v["status"] == "FAIL" and v["failure_class"] == "missing_shell_pool_telemetry",
   "absent shell_pool across all events FAILS instead of claiming no shell fallback")

# Missing final heartbeat field (partial omission) and negative values must FAIL
for key, cls in (("host_rb_reason", "missing_rollback_telemetry"),
                 ("oom", "missing_memory_oom"),
                 ("spill", "missing_memory_spill")):
    t = tape()
    [e for e in t if e.get("event") == "heartbeat"][-1].pop(key, None)
    v = g.grade(t, 0, "order1")
    ok(v["status"] == "FAIL" and v["failure_class"] == cls,
       f"omitting {key} on final heartbeat FAILS {cls}")

# Real OOM on an earlier heartbeat must NOT be masked when final heartbeat omits oom
t = tape()
hbs = [e for e in t if e.get("event") == "heartbeat"]
hbs[10]["oom"] = 2
hbs[-1].pop("oom", None)
v = g.grade(t, 0, "order1")
ok(v["status"] == "FAIL" and v["failure_class"] == "memory_oom"
   and any(f["class"] == "missing_memory_oom" for f in v["failures"]),
   "real OOM is primary failure even when final heartbeat omits oom")

for key in ("oom", "spill"):
    t = tape()
    [e for e in t if e.get("event") == "heartbeat"][-1][key] = -1
    v = g.grade(t, 0, "order1")
    ok(v["status"] == "FAIL" and v["failure_class"] == f"invalid_memory_{key}",
       f"negative {key} FAILS invalid_memory_{key}")

t = tape()
reserves(t)[0]["shell_pool"][3] = -1
v = g.grade(t, 0, "order1")
ok(v["status"] == "FAIL" and v["failure_class"] == "invalid_shell_pool",
   "negative shell_pool fallback FAILS invalid_shell_pool")

t = tape()
reserves(t)[0]["lost"] = -1
v = g.grade(t, 0, "order1")
ok(v["status"] == "FAIL" and v["failure_class"] == "invalid_admit_lost",
   "negative admit_diag lost FAILS invalid_admit_lost")

print(f"PASS test_split_dims_return_grade: {checks} checks")
