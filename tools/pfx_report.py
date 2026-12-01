#!/usr/bin/env python3
"""C82 PERF-PARTICLE-DIAG report (layout v2): read a run's telemetry.ndjson (or
a run dir) and print, per run, the completeness of the "pfx" windows, the
worst heartbeat window by particle us with its type mix, entity scan visits /
us, block-collision us, TPS, and the deciding line.

Telemetry only. The heartbeat tail piece exists only in a diagnostic build
(CW_PARTICLE_DIAG=1) on perf_stress_5m (source/particle_diag.h,
hw_telemetry.h):
  "pfx":{"s":[PDS_COUNT],"t":[PDT_COUNT],"es":[PDE_COUNT],"ec":[PDE_COUNT]}
and "fxs"[1] is the particle bucket's wall us of the same window (C76).

All times are WALL intervals (they include any preemption); none is a CPU
share. Scheduled-away time is NOT measured (libogc has no per-thread CPU
time or switch count): pu_srv_ran is a count and is never a decision input.
The clock-read cost inside the intervals is calibrated per window (empty
timed pairs, s[cal_pairs] / s[cal_ns]) and subtracted before deciding.

usage: tools/pfx_report.py <run dir | telemetry.ndjson> [...]
       tools/pfx_report.py --selftest
Every printed line starts with "C82PFX". The line "C82PFX DECIDE" names the
dominant measured cost inside the particle bucket of the worst window:
ENTITY_SCAN or BLOCK_COLLISION when that calibrated share alone is >= 50 %,
otherwise UNKNOWN with the reason. It is UNKNOWN whenever windows are missing.
"""
import json
import os
import sys
import tempfile

S = ["version", "window", "client_ticks", "limit_frames", "capped", "discarded_ms",
     "pu_calls", "pu_max_us", "particle_ticks", "coll_updates", "coll_us",
     "scan_calls", "scan_visits", "scan_us", "scan_max_list", "scan_boats",
     "pu_srv_ran", "spawn_culled", "spawn_evicted", "entities", "cal_pairs", "cal_ns"]
T = ["other", "terrain", "portal", "spawner_flame", "beta_smoke", "reddust", "lava",
     "splash", "explode", "item_crack", "bubble", "drown_bubble", "flame", "ember",
     "heart", "note", "rain_drop", "wolf_splash", "smoke_plain"]
E = ["external", "rain", "note", "block_break", "block_hit", "explosion", "tnt_fuse",
     "mob_death", "water_entry", "boat_wake", "lava_pop", "lava_trail", "torch",
     "redstone_torch", "redstone_wire", "portal", "furnace_spawner", "wolf_fx",
     "wolf_splash", "drown", "slime", "snowball", "smoke_puff", "bubble_tick",
     "bubble_rpc", "splash_tick", "splash_rpc", "smoke_tick", "smoke_rpc", "dust"]
VERSION = 2
PFX_PROFILE = "perf_stress_5m"
DOMINANT = 0.5  # a calibrated component alone must reach this share of the bucket


def load(path):
    """Heartbeats in order, the unparseable heartbeat count, and the run-end
    rows: (heartbeats seen before it, row) for every "profile_done" (main.c
    emits it once, after the final heartbeat: the device's run-end row)."""
    if os.path.isdir(path):
        path = os.path.join(path, "telemetry.ndjson")
    hbs, bad, ends = [], 0, []
    with open(path, errors="ignore") as f:
        for line in f:
            if '"event":"profile_done"' in line:
                try:
                    ends.append((len(hbs), json.loads(line)))
                except ValueError:
                    pass  # an unparseable end row is not evidence of the end
                continue
            if '"event":"heartbeat"' not in line:
                continue
            try:
                hbs.append(json.loads(line))
            except ValueError:
                bad += 1
    return path, hbs, bad, ends


def is_tick(v):
    return isinstance(v, int) and not isinstance(v, bool)


def top(names, values, n=6):
    pairs = sorted(((v, k) for k, v in zip(names, values) if v), reverse=True)[:n]
    return ",".join("%s=%d" % (k, v) for v, k in pairs) or "-"


def pct(a, b):
    return 100.0 * a / b if b else 0.0


def pfx_ok(p):
    return (isinstance(p, dict) and len(p.get("s", [])) == len(S)
            and len(p.get("t", [])) == len(T) and len(p.get("es", [])) == len(E)
            and len(p.get("ec", [])) == len(E) and p["s"][0] == VERSION)


def completeness(hbs, bad, ends, out):
    """Independent evidence: the heartbeat "tick" (one per emitted heartbeat,
    every heartbeat of the run; a heartbeat without a numeric tick fails) against
    the pfx window sequence s[1] (one per heartbeat while the diagnostic is
    armed), and the device's "profile_done" run-end row after the last heartbeat
    (without it the capture may be cut short). Returns True when complete."""
    profiles = sorted({str(o.get("profile")) for o in hbs})
    with_pfx = [i for i, o in enumerate(hbs) if pfx_ok(o.get("pfx"))]
    shape_bad = sum(1 for o in hbs if "pfx" in o and not pfx_ok(o.get("pfx")))
    tickless = sum(1 for o in hbs if not is_tick(o.get("tick")))
    out.append("C82PFX heartbeats %d (unparseable %d) profiles %s with_pfx %d bad_shape %d"
               % (len(hbs), bad, ",".join(profiles) or "-", len(with_pfx), shape_bad))
    if not with_pfx:
        if PFX_PROFILE in profiles:
            out.append("C82PFX MISSING all windows: %d %s heartbeats carry no v%d pfx piece "
                       "(build without CW_PARTICLE_DIAG=1, or every piece left out)"
                       % (len(hbs), PFX_PROFILE, VERSION))
        else:
            out.append("C82PFX no pfx windows expected (profile %s is not %s)"
                       % (",".join(profiles) or "-", PFX_PROFILE))
        return False
    first, last = with_pfx[0], with_pfx[-1]
    span = hbs[first:last + 1]
    interior_without = sum(1 for o in span if not pfx_ok(o.get("pfx")))
    trailing_without = len(hbs) - 1 - last
    leading_without = first
    span_ticks = sorted({o.get("tick") for o in span if is_tick(o.get("tick"))})
    lost_lines = (span_ticks[-1] - span_ticks[0] + 1 - len(span_ticks)) if span_ticks else 0
    seqs = [hbs[i]["pfx"]["s"][1] for i in with_pfx]
    seq_gaps = sum(b - a - 1 for a, b in zip(seqs, seqs[1:]) if b > a + 1)
    seq_back = sum(1 for a, b in zip(seqs, seqs[1:]) if b <= a)
    offsets = {hbs[i]["tick"] - hbs[i]["pfx"]["s"][1] for i in with_pfx
               if is_tick(hbs[i].get("tick"))}
    first_seq = seqs[0]
    out.append("C82PFX windows seq %d..%d first_tick %s last_tick %s | leading_without_pfx %d "
               "interior_without_pfx %d trailing_without_pfx %d lost_heartbeat_lines %d "
               "seq_gaps %d seq_backwards %d tick_seq_offsets %d"
               % (first_seq, seqs[-1], hbs[first].get("tick"), hbs[last].get("tick"),
                  leading_without, interior_without, trailing_without, lost_lines,
                  seq_gaps, seq_back, len(offsets)))
    problems = []
    end = ends[-1] if ends else None
    after_end = len(hbs) - end[0] if end else 0
    out.append("C82PFX run_end %s heartbeats_without_tick %d"
               % ("profile_done status %s after %d heartbeats (%d after it, %d end rows)"
                  % (end[1].get("status"), end[0], after_end, len(ends))
                  if end else "none", tickless))
    if first_seq != 1:
        problems.append("first window seq %d (windows 1..%d missing)" % (first_seq, first_seq - 1))
    if interior_without:
        problems.append("%d heartbeats inside the run without pfx" % interior_without)
    if trailing_without:
        problems.append("%d trailing heartbeats without pfx" % trailing_without)
    if lost_lines:
        problems.append("%d heartbeat lines lost (tick gaps)" % lost_lines)
    if seq_gaps or seq_back:
        problems.append("window seq gaps %d backwards %d" % (seq_gaps, seq_back))
    if len(offsets) > 1:
        problems.append("tick-seq offset changed %d times" % (len(offsets) - 1))
    if tickless:
        problems.append("%d heartbeats without a numeric tick" % tickless)
    if end is None:
        problems.append("no profile_done run-end row (capture may be cut short)")
    elif after_end:
        problems.append("%d heartbeats after the profile_done run-end row" % after_end)
    if shape_bad:
        problems.append("%d pfx pieces with a wrong shape/version" % shape_bad)
    if bad:
        problems.append("%d unparseable heartbeat lines" % bad)
    if problems:
        out.append("C82PFX MISSING " + "; ".join(problems))
        return False
    out.append("C82PFX COMPLETE every heartbeat from window 1 to the profile_done run-end "
               "row carries pfx and a tick (%d leading heartbeats before the diagnostic "
               "armed)" % leading_without)
    return True


def report_lines(arg):
    path, hbs, bad, ends = load(arg)
    run = os.path.basename(os.path.dirname(os.path.abspath(path)))
    out = ["C82PFX run %s" % run]
    complete = completeness(hbs, bad, ends, out)
    rows, prev = [], None
    for o in hbs:
        tps = None
        if prev is not None:
            dt = (o.get("up_ms") or 0) - (prev.get("up_ms") or 0)
            ds = (o.get("server_time") or 0) - (prev.get("server_time") or 0)
            if dt > 0:
                tps = 1000.0 * ds / dt
        prev = o
        if pfx_ok(o.get("pfx")):
            fxs = o.get("fxs") if isinstance(o.get("fxs"), list) else []
            rows.append((o, o["pfx"], fxs, tps))
    if not rows:
        out.append("C82PFX DECIDE -> UNKNOWN (no pfx windows)")
        return out
    tot = [sum(p["s"][i] for _, p, _, _ in rows) for i in range(len(S))]
    out.append("C82PFX run totals client_ticks %d capped %d discarded_ms %d coll_us %d "
               "scan_calls %d scan_visits %d scan_us %d culled %d evicted %d "
               "cal_pairs %d cal_ns %d"
               % (tot[2], tot[4], tot[5], tot[10], tot[11], tot[12], tot[13],
                  tot[17], tot[18], tot[20], tot[21]))
    o, p, fxs, tps = max(rows, key=lambda r: r[2][1] if len(r[2]) > 1 else -1)
    s = dict(zip(S, p["s"]))
    part_us = fxs[1] if len(fxs) > 1 else 0
    out.append("C82PFX worst beat %s window %d part_us(wall) %d tps %s client_ticks %d "
               "limit_frames %d capped %d discarded_ms %d yields %s longest_run_us %s "
               "pu_calls %d pu_max_us(wall) %d entities %d"
               % (o.get("tick"), s["window"], part_us,
                  "%.2f" % tps if tps is not None else "n/a", s["client_ticks"],
                  s["limit_frames"], s["capped"], s["discarded_ms"],
                  fxs[9] if len(fxs) > 9 else "n/a", fxs[10] if len(fxs) > 10 else "n/a",
                  s["pu_calls"], s["pu_max_us"], s["entities"]))
    out.append("C82PFX worst types %s | live particle-ticks %d coll_updates %d"
               % (top(T, p["t"]), s["particle_ticks"], s["coll_updates"]))
    out.append("C82PFX worst emitters spawned %s | collision ticks %s"
               % (top(E, p["es"]), top(E, p["ec"])))
    # Calibration: one empty timed pair = the read-to-read cost r of the clock.
    # A timed interval contains ~one r of its own reads plus 2 r per nested
    # timed pair; the bucket (fxs[1]) contains every diagnostic read.
    r_us = (s["cal_ns"] / s["cal_pairs"] / 1000.0) if s["cal_pairs"] else None
    if r_us is not None:
        scan_cal = s["scan_us"] - r_us * s["scan_calls"]
        coll_cal = s["coll_us"] - r_us * (s["coll_updates"] + 2 * s["scan_calls"])
        block_cal = coll_cal - scan_cal
        reads = 2 * (s["coll_updates"] + s["scan_calls"] + s["cal_pairs"] + s["pu_calls"])
        instr_us = r_us * reads
        part_cal = part_us - instr_us
    else:
        scan_cal = coll_cal = block_cal = instr_us = part_cal = 0.0
    out.append("C82PFX worst scan calls %d visits %d (%.1f/call, max list %d, boats %d) "
               "wall scan_us %d coll_us %d | clock pair %s us -> calibrated scan_us %.0f "
               "block_us %.0f, diag clock reads in bucket %.0f us (counters/classification "
               "not calibrated)"
               % (s["scan_calls"], s["scan_visits"],
                  s["scan_visits"] / s["scan_calls"] if s["scan_calls"] else 0.0,
                  s["scan_max_list"], s["scan_boats"], s["scan_us"], s["coll_us"],
                  "%.3f" % r_us if r_us is not None else "n/a", scan_cal, block_cal,
                  instr_us))
    out.append("C82PFX worst server_advanced_calls %d (a COUNT of particle_update calls "
               "during which the server loop counters moved; not a duration, not a "
               "decision input: scheduled-away time is not measured)" % s["pu_srv_ran"])
    if not complete:
        verdict = "UNKNOWN (windows missing: see C82PFX MISSING; the worst window may be lost)"
    elif part_us <= 0:
        verdict = "UNKNOWN (no fxs[1] particle bucket in the worst window)"
    elif r_us is None:
        verdict = "UNKNOWN (uncalibrated: cal_pairs 0)"
    elif part_cal <= 0 or instr_us >= DOMINANT * part_us:
        verdict = "UNKNOWN (diagnostic clock reads %.0f us >= half of the %d us bucket)" % (
            instr_us, part_us)
    elif scan_cal >= DOMINANT * part_cal:
        verdict = "ENTITY_SCAN"
    elif block_cal >= DOMINANT * part_cal:
        verdict = "BLOCK_COLLISION"
    else:
        verdict = ("UNKNOWN (no measured component >= %d%%; the rest is the update loop, "
                   "uncalibrated counters and any blocking/preemption, which is not "
                   "measured)" % int(DOMINANT * 100))
    rest = part_cal - max(0.0, scan_cal) - max(0.0, block_cal)
    out.append("C82PFX DECIDE wall part_us %d calibrated %.0f: scan %.1f%% block %.1f%% "
               "unattributed %.1f%% -> %s"
               % (part_us, part_cal, pct(scan_cal, part_cal), pct(block_cal, part_cal),
                  pct(rest, part_cal), verdict))
    return out


# ---------------------------------------------------------------- selftest
def _hb(tick, pfx=None, fxs1=0, profile=PFX_PROFILE, up=None):
    o = {"event": "heartbeat", "profile": profile, "tick": tick,
         "up_ms": up if up is not None else 1000 * tick, "server_time": 20 * tick,
         "fxs": [0, fxs1] + [0] * 10}
    if pfx is not None:
        o["pfx"] = pfx
    return o


def _done(status="ok", profile=PFX_PROFILE):
    return {"event": "profile_done", "profile": profile, "status": status}


def _pfx(seq, **kv):
    s = [0] * len(S)
    s[0] = VERSION
    s[1] = seq
    s[S.index("pu_calls")] = 20
    s[S.index("cal_pairs")] = 40
    s[S.index("cal_ns")] = 40 * 100  # 0.1 us per clock pair
    for k, v in kv.items():
        s[S.index(k)] = v
    return {"s": s, "t": [0] * len(T), "es": [0] * len(E), "ec": [0] * len(E)}


def _run(rows):
    d = tempfile.mkdtemp(prefix="pfx_selftest_")
    p = os.path.join(d, "telemetry.ndjson")
    with open(p, "w") as f:
        for o in rows:
            f.write((o if isinstance(o, str) else json.dumps(o, separators=(",", ":"))) + "\n")
    lines = report_lines(d)
    os.remove(p)
    os.rmdir(d)
    return lines


def _decide(lines):
    return [l for l in lines if l.startswith("C82PFX DECIDE")][0].split("-> ", 1)[1]


def selftest():
    fails = []

    def check(name, cond, lines):
        if not cond:
            fails.append(name)
            print("FAIL", name)
            print("\n".join("    " + l for l in lines))
        else:
            print("ok  ", name)

    quiet = dict(coll_updates=100, coll_us=1000, scan_calls=300, scan_us=500)
    big_scan = dict(coll_updates=1000, coll_us=60000, scan_calls=3000, scan_us=50000)
    # 1. complete run, scan dominates after calibration -> ENTITY_SCAN
    rows = [_hb(5), _hb(6, _pfx(1, **quiet), 2000), _hb(7, _pfx(2, **big_scan), 80000),
            _hb(8, _pfx(3, **quiet), 2000), _done()]
    l = _run(rows)
    check("complete + scan dominant -> ENTITY_SCAN",
          _decide(l) == "ENTITY_SCAN" and any("C82PFX COMPLETE" in x for x in l), l)
    # 2. the bucket is mostly unattributed, server loop advanced -> UNKNOWN, never SCHEDULING
    rows = [_hb(1, _pfx(1, pu_srv_ran=20, **quiet), 90000), _hb(2, _pfx(2, **quiet), 2000),
            _done()]
    l = _run(rows)
    check("rest dominant + pu_srv_ran -> UNKNOWN, no SCHEDULING",
          _decide(l).startswith("UNKNOWN (no measured component")
          and not any("SCHEDULING" in x for x in l), l)
    # 3. calibration flips a raw scan majority: 3000 calls x 10 us clock pair
    cal = dict(coll_updates=1000, coll_us=62000, scan_calls=3000, scan_us=50000,
               cal_pairs=40, cal_ns=40 * 10000)
    rows = [_hb(1, _pfx(1, **cal), 80000), _done()]
    l = _run(rows)
    check("clock-read cost subtracted before deciding (raw 62% scan -> UNKNOWN)",
          _decide(l).startswith("UNKNOWN (diagnostic clock reads"), l)
    # 4. block collision dominant
    blk = dict(coll_updates=1000, coll_us=60000, scan_calls=3000, scan_us=3000)
    l = _run([_hb(1, _pfx(1, **blk), 70000), _done()])
    check("block dominant -> BLOCK_COLLISION", _decide(l) == "BLOCK_COLLISION", l)
    # 5. a left-out window (seq gap) -> MISSING + UNKNOWN even if the rest is clear
    rows = [_hb(1, _pfx(1, **big_scan), 80000), _hb(2), _hb(3, _pfx(3, **quiet), 2000)]
    l = _run(rows)
    check("interior heartbeat without pfx -> MISSING, UNKNOWN",
          any(x.startswith("C82PFX MISSING") and "inside the run" in x for x in l)
          and _decide(l).startswith("UNKNOWN (windows missing"), l)
    # 6. lost heartbeat line (tick gap) and seq gap
    rows = [_hb(1, _pfx(1, **big_scan), 80000), _hb(3, _pfx(3, **quiet), 2000)]
    l = _run(rows)
    check("lost line (tick gap) -> MISSING",
          any("1 heartbeat lines lost" in x for x in l)
          and _decide(l).startswith("UNKNOWN (windows missing"), l)
    # 7. leading windows lost (first seq 4), trailing heartbeat without pfx
    rows = [_hb(4, _pfx(4, **big_scan), 80000), _hb(5, _pfx(5, **quiet), 2000), _hb(6)]
    l = _run(rows)
    check("leading windows + trailing heartbeat -> MISSING",
          any("windows 1..3 missing" in x and "1 trailing heartbeats" in x for x in l), l)
    # 8. perf_stress run with no pfx at all -> loud MISSING
    l = _run([_hb(1), _hb(2)])
    check("perf_stress without any pfx -> MISSING all windows",
          any(x.startswith("C82PFX MISSING all windows") for x in l)
          and _decide(l).startswith("UNKNOWN"), l)
    # 9. another profile: absence is expected, not MISSING
    l = _run([_hb(1, profile="far_idle_2m"), _hb(2, profile="far_idle_2m")])
    check("other profile -> no pfx expected", any("no pfx windows expected" in x for x in l)
          and not any("MISSING" in x for x in l), l)
    # 10. a v1 piece (20 scalars) is a wrong shape, not silently used
    v1 = _pfx(1, **quiet)
    v1["s"] = v1["s"][:20]
    v1["s"][0] = 1
    l = _run([_hb(1, v1, 2000), _hb(2, _pfx(1, **quiet), 2000)])
    check("v1 piece counted as bad shape -> MISSING", any("bad_shape 1" in x for x in l)
          and any(x.startswith("C82PFX MISSING") for x in l), l)
    # 11. an unparseable heartbeat line is reported
    c = (",", ":")
    l = _run([json.dumps(_hb(1, _pfx(1, **quiet), 2000), separators=c),
              '{"event":"heartbeat",broken',
              json.dumps(_hb(2, _pfx(2, **quiet), 2000), separators=c)])
    check("unparseable heartbeat -> MISSING", any("1 unparseable" in x for x in l), l)
    # 12. R96: a capture cut short after window 1 (no profile_done run-end row) must
    # not print COMPLETE or decide, however clean its windows look
    l = _run([_hb(1, _pfx(1, **big_scan), 80000)])
    check("cut-short capture (no run-end row) -> MISSING, UNKNOWN",
          any(x.startswith("C82PFX MISSING") and "no profile_done run-end row" in x for x in l)
          and not any(x.startswith("C82PFX COMPLETE") for x in l)
          and _decide(l).startswith("UNKNOWN (windows missing"), l)
    # 12b. a heartbeat AFTER the run-end row means the end row is not the end
    l = _run([_hb(1, _pfx(1, **big_scan), 80000), _done(), _hb(2, _pfx(2, **quiet), 2000)])
    check("heartbeat after the run-end row -> MISSING",
          any("1 heartbeats after the profile_done run-end row" in x for x in l)
          and _decide(l).startswith("UNKNOWN (windows missing"), l)
    # 13. R96: a heartbeat without a numeric tick must not pass (it used to count
    # as tick 0 and a tickless seq-1 window printed COMPLETE)
    nt = _hb(1, _pfx(1, **big_scan), 80000)
    del nt["tick"]
    l = _run([nt, _done()])
    check("heartbeat without a tick -> MISSING, UNKNOWN",
          any(x.startswith("C82PFX MISSING") and "1 heartbeats without a numeric tick" in x
              for x in l)
          and not any(x.startswith("C82PFX COMPLETE") for x in l)
          and _decide(l).startswith("UNKNOWN (windows missing"), l)
    # 13b. a non-integer tick (string, bool) is not a tick either
    st = _hb(1, _pfx(1, **big_scan), 80000)
    st["tick"] = "1"
    bt = _hb(2, _pfx(2, **quiet), 2000)
    bt["tick"] = True
    l = _run([st, bt, _done()])
    check("string / bool tick -> MISSING",
          any("2 heartbeats without a numeric tick" in x for x in l)
          and _decide(l).startswith("UNKNOWN (windows missing"), l)
    print("%s pfx_report selftest: %d checks, %d failures"
          % ("FAIL" if fails else "PASS", 15, len(fails)))
    return 1 if fails else 0


def main(argv):
    if len(argv) == 2 and argv[1] == "--selftest":
        return selftest()
    if len(argv) < 2:
        print(__doc__)
        return 2
    for a in argv[1:]:
        print("\n".join(report_lines(a)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
