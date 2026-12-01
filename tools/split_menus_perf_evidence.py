"""split_menus_perf_5m (SPLITMENU-PERF) collector contract; imported by the Wii collector.

The device (source/game/split_menus_perf_script.c, test-profile builds) sends
observer rows {"event":"split_menus_perf","schema":1,"run_id","seq","marker",
"ms","mode","menu",...} in this order, seq contiguous from 1:

  run_begin    the world mode (creative or not), the hold length, the fixture
               cells, the host's filled bag
  open, window twice per (mode, menu): full screen first, then split, each
               over ingame, bag, chest, large_chest, furnace, dispenser.
               `open` says what is DRAWN for each player once the menu is up;
               `window` is that menu held open: frame time p50 / p95 / max /
               mean, GP-finish and vsync waits, the CPU rest, draw-section
               and world-render time, immediate draw calls and quads of the
               whole frame, world display-list calls, the server tick's
               random-tick / block-tick split (s_dbg_rt_us / s_dbg_wt_us),
               MEM1 free, the robot's presses and clicks, and the frame-time
               histogram
  split_ready  between the two halves: two views, the guest's bag filled;
               `stale_pane` names a menu that was already up in a pane when
               the split appeared (a product finding the robot records and
               closes; "none" twice is the expected case)
  done         after the twelfth window
  profile_done status "ok"

A `fail` marker names the driver's reason and the step it stopped in.

PASS needs ALL of: every marker above in order with contiguous seq; the right
menu OBSERVED for every player of that mode (full: one view, player 2 shows
nothing; split: two views, both players show the menu; the bag is the
creative picker in a creative world, the inventory otherwise); every window
row well formed and self-consistent: the histogram sums to its frames, a full
hold, frames x mean equal to that hold (one frame of slack), the mean inside
what the histogram allows, the maximum in its highest bin, p50 and p95 exactly
the histogram's (stats_problems below); the histogram truncated only the way
the device truncates it (a full row of 64 bins, the left-out frames above
them), with p50 always inside the listed bins; the robot's click triple in every menu window and none
in the ingame baselines; filled bags; at least one server-accepted transaction
per player in every container window; NO frame in any window as long as the
main-loop stall watchdog's bound (STALL_US, source/platform/watchdog.h); the
`done` marker; profile_done "ok".

It grades NO frame-time budget. The summary carries the numbers (and each
menu's difference from the same mode's ingame baseline); the threshold
decision is the lead's.
"""

PROFILE = "split_menus_perf_5m"
EVENT = "split_menus_perf"
MODES = ("full", "split")
MENUS = ("ingame", "bag", "chest", "large_chest", "furnace", "dispenser")
CONTAINERS = ("chest", "large_chest", "furnace", "dispenser")
OPEN_KINDS = ("none", "inventory", "creative", "chest", "large_chest",
              "furnace", "dispenser", "other")
# The main-loop stall watchdog reports a HANG when the render loop has not
# beaten for 3000 ms (source/platform/watchdog.h). A measured frame that long
# is a stall, whatever the budget turns out to be.
STALL_US = 3000000
HOLD_MS = 12000        # SMP_HOLD_MS
HOLD_GRACE_MS = 3000   # SMP_HOLD_GRACE_MS
BIN_US = 500           # SMP_HIST_BIN_US
HIST_BINS = 201        # SMP_HIST_BINS
HIST_ROW_MAX = 64      # SMP_HIST_ROW_MAX
CLICKS = 3             # the robot's pick / swap / put
# A 12 s hold is at least this many frames unless the console ran below
# 5 frames a second, which the frame times themselves then show.
MIN_FRAMES = 60


def _int(v):
    return type(v) is int and v >= 0


def _ints(v, n):
    return type(v) is list and len(v) == n and all(_int(x) for x in v)


def percentile_from_hist(hist, frames, pct, mx):
    """The device's own rule (smp_percentile): the upper edge of the bin that
    holds the pct-th frame; the overflow bin answers the exact maximum. None
    when that frame lies in bins the row did not list (hist_more)."""
    need = max(1, (frames * pct + 99) // 100)
    seen = 0
    for b, count in hist:
        seen += count
        if seen >= need:
            return mx if b == HIST_BINS - 1 else (b + 1) * BIN_US
    return None


def stats_problems(frames, hold_ms, frame_us, hist, hist_more):
    """Round 2 (Astra): the numbers of one window must agree with each other.
    The histogram is the measurement; hold_ms, frames, mean, max, p50 and p95
    are all derived from the same frames, so each is checked against it.
    Returns a list of texts (empty = consistent). Call only with a well
    formed histogram whose counts sum to `frames`."""
    p50, p95, mx, mean = frame_us
    out = []
    if frames < 1 or mean < 1 or mx < 1:
        return ["no measured frame time (frames %d, mean %d us, max %d us)"
                % (frames, mean, mx)]
    # 1. Duration. The samples are consecutive main-loop periods of the hold,
    # so their sum (frames x mean, the mean being floored) is the hold itself
    # give or take the frame at each end.
    total = frames * mean
    slack = mx + frames + 2000 + hold_ms * 5  # one frame, the floor, 2 ms, 0.5 %
    if abs(total - hold_ms * 1000) > slack:
        out.append("frames x mean = %d us is not the %d ms hold (allowed +/- %d us)"
                   % (total, hold_ms, slack))
    # 2. The sum against the histogram's own bounds: a frame in bin b took
    # b*500 .. b*500+499 us; a frame in the overflow bin at most the maximum;
    # a frame the row did not list at least one bin past the last listed.
    last = hist[-1][0] if hist else -1
    lo = sum(c * b * BIN_US for b, c in hist) + hist_more * (last + 1) * BIN_US
    hi = sum(c * (mx if b == HIST_BINS - 1 else b * BIN_US + BIN_US - 1)
             for b, c in hist) + hist_more * mx
    if total + frames < lo or total > hi:
        out.append("mean %d us x %d frames = %d us is outside what the "
                   "histogram allows (%d..%d us)" % (mean, frames, total, lo, hi))
    # 3. The maximum is the highest frame: it lies in the highest used bin.
    if hist_more == 0 and hist:
        if last == HIST_BINS - 1:
            ok = mx >= last * BIN_US
        else:
            ok = last * BIN_US <= mx < (last + 1) * BIN_US
        if not ok:
            out.append("max %d us is not in the histogram's highest bin %d" % (mx, last))
    elif hist and mx < (last + 1) * BIN_US:
        out.append("max %d us is below frames the row did not list" % mx)
    # 4. The percentiles are the histogram's.
    for name, pct, got in (("p50", 50, p50), ("p95", 95, p95)):
        want = percentile_from_hist(hist, frames, pct, mx)
        if want is None:
            # The frame lies in a bin above the listed ones (hist_more). p50
            # must never be there: a row that cannot show where half its
            # frames are is no evidence. p95 may be, and is then the upper
            # edge of a higher bin that starts at or below the maximum, or
            # the maximum itself when that bin is the overflow bin.
            edge_ok = (got % BIN_US == 0 and got >= (last + 2) * BIN_US
                       and got - BIN_US <= mx and got <= (HIST_BINS - 1) * BIN_US)
            over_ok = got == mx and mx >= (HIST_BINS - 1) * BIN_US
            if pct == 50:
                out.append("the listed bins hold too few frames to verify p50")
            elif not (edge_ok or over_ok):
                out.append("%s %d us is not a bin above the listed ones "
                           "(bins %d.. up to the max %d us)"
                           % (name, got, last + 1, mx))
        elif got != want:
            out.append("%s %d us, the histogram says %d us" % (name, got, want))
    return out


def expected_open(menu, creative):
    if menu == "ingame":
        return "none"
    if menu == "bag":
        return "creative" if creative else "inventory"
    return menu


class SplitMenusPerfEvidence:
    def __init__(self, run_id=None):
        self.run_id = run_id
        self.errors = []
        self.seq = 0
        self.begin = None
        self.creative = None
        self.split_ready = None
        # What was up in each pane when the split appeared, before the robot
        # opened anything there. Anything but "none" is a product finding
        # (reported, not graded here: this contract grades the measurement).
        self.stale_pane = None
        self.opened = None      # (mode, menu) of an open row awaiting its window
        self.windows = []       # the summary rows, in order
        self.done_row = None
        self.fail_row = None
        self.done = None        # profile_done status

    def _err(self, msg):
        if msg not in self.errors:
            self.errors.append(msg)

    def _expect(self):
        """The (mode, menu) the next open / window row must carry."""
        k = len(self.windows)
        if k >= len(MODES) * len(MENUS):
            return None
        return MODES[k // len(MENUS)], MENUS[k % len(MENUS)]

    def note(self, ev):
        if ev.get("event") != EVENT:
            return
        if self.run_id is not None and ev.get("run_id") not in (None, self.run_id):
            self._err("run_id mismatch on %s" % ev.get("marker"))
            return
        if ev.get("schema") != 1:
            self._err("unknown schema %r" % (ev.get("schema"),))
            return
        self.seq += 1
        if ev.get("seq") != self.seq:
            self._err("seq %r where %d was due (a row was lost or repeated)"
                      % (ev.get("seq"), self.seq))
            self.seq = ev.get("seq") if _int(ev.get("seq")) else self.seq
        marker = ev.get("marker")
        if self.done_row is not None or self.fail_row is not None:
            self._err("row %r after the run ended" % (marker,))
            return
        if marker == "fail":
            self.fail_row = ev
            self._err("device failed: %s at step %s (%s %s, views %s, open %s)"
                      % (ev.get("reason"), ev.get("step"), ev.get("mode"),
                         ev.get("menu"), ev.get("views"), ev.get("open")))
            return
        if marker == "run_begin":
            self._note_begin(ev)
        elif marker == "split_ready":
            self._note_split_ready(ev)
        elif marker == "open":
            self._note_open(ev)
        elif marker == "window":
            self._note_window(ev)
        elif marker == "done":
            self._note_done(ev)
        else:
            self._err("unknown marker %r" % (marker,))

    def _note_begin(self, ev):
        if self.begin is not None or self.seq != 1:
            self._err("run_begin is not the first row")
            return
        self.begin = ev
        if type(ev.get("creative")) is not bool:
            self._err("run_begin without the world mode")
            return
        self.creative = ev["creative"]
        if ev.get("hold_ms") != HOLD_MS or ev.get("bin_us") != BIN_US:
            self._err("run_begin hold_ms/bin_us %r/%r differ from the contract's %d/%d"
                      % (ev.get("hold_ms"), ev.get("bin_us"), HOLD_MS, BIN_US))
        for cell in ("host", "chest", "large_chest", "furnace", "dispenser"):
            v = ev.get(cell)
            if not (type(v) is list and len(v) == 3
                    and all(type(x) is int for x in v)):
                self._err("run_begin without the %s cell" % cell)
        items = ev.get("items")
        if not _ints(items, 2) or items[0] < 1:
            self._err("run_begin: the host's bag was not filled")

    def _note_split_ready(self, ev):
        if self.split_ready is not None:
            self._err("duplicate split_ready")
            return
        if len(self.windows) != len(MENUS) or self.opened is not None:
            self._err("split_ready before the full-screen half finished")
        self.split_ready = ev
        items = ev.get("items")
        stale = ev.get("stale_pane")
        if not (type(stale) is list and len(stale) == 2
                and all(k in OPEN_KINDS for k in stale)):
            self._err("split_ready without stale_pane")
        else:
            self.stale_pane = stale
        if ev.get("views") != 2:
            self._err("split_ready with %r views" % (ev.get("views"),))
        if not _ints(items, 2) or items[0] < 1 or items[1] < 1:
            self._err("split_ready: a bag was not filled (items %r)" % (items,))

    def _check_place(self, ev, what):
        """A row is the one that is due, with the right menu observed."""
        want = self._expect()
        if self.begin is None:
            self._err("%s before run_begin" % what)
            return None
        if want is None:
            self._err("%s after the twelfth window" % what)
            return None
        mode, menu = want
        if mode == "split" and self.split_ready is None:
            self._err("split %s before split_ready" % what)
        if ev.get("mode") != mode or ev.get("menu") != menu:
            self._err("%s for %r/%r where %s/%s was due"
                      % (what, ev.get("mode"), ev.get("menu"), mode, menu))
            return None
        kind = expected_open(menu, bool(self.creative))
        views = 1 if mode == "full" else 2
        want_open = [kind, "none" if mode == "full" else kind]
        if ev.get("views") != views or ev.get("open") != want_open:
            self._err("%s %s/%s: observed views %r open %r, need views %d open %r"
                      % (what, mode, menu, ev.get("views"), ev.get("open"),
                         views, want_open))
        return want

    def _note_open(self, ev):
        if self.opened is not None:
            self._err("open %r/%r before the previous window row"
                      % (ev.get("mode"), ev.get("menu")))
        want = self._check_place(ev, "open")
        self.opened = want

    def _note_window(self, ev):
        want = self._check_place(ev, "window")
        if want is None:
            return
        if self.opened != want:
            self._err("window %s/%s without its open marker" % want)
        self.opened = None
        mode, menu = want
        label = "%s/%s" % want
        ok = (_int(ev.get("frames")) and _int(ev.get("hold_ms"))
              and _ints(ev.get("frame_us"), 4) and _ints(ev.get("gpu_us"), 2)
              and _ints(ev.get("vsync_us"), 2) and _int(ev.get("cpu_us"))
              and _ints(ev.get("draw_us"), 2) and _int(ev.get("render_us"))
              and _int(ev.get("screen_us")) and _ints(ev.get("calls"), 3)
              and _ints(ev.get("quads"), 3) and _int(ev.get("dlcalls"))
              and _ints(ev.get("srv_us"), 2)
              and _ints(ev.get("mem1"), 2) and _ints(ev.get("items"), 2)
              and _ints(ev.get("accepts"), 2) and _int(ev.get("presses"))
              and _int(ev.get("clicks")) and ev.get("bin_us") == BIN_US
              and type(ev.get("hist")) is list and _int(ev.get("hist_more")))
        if not ok:
            self._err("window %s: malformed row" % label)
            # Count it, so the next row is judged against the next menu and
            # one bad row is one error, not a cascade.
            self.windows.append({"mode": mode, "menu": menu, "malformed": True})
            return
        frames = ev["frames"]
        p50, p95, mx, mean = ev["frame_us"]
        hist = ev["hist"]
        hist_ok = (len(hist) <= HIST_ROW_MAX
                   and all(_ints(b, 2) and b[0] < HIST_BINS and b[1] >= 1
                           for b in hist)
                   and all(hist[i][0] < hist[i + 1][0]
                           for i in range(len(hist) - 1)))
        # Round 3 (Astra r2): the device's truncation has ONE shape. It lists
        # its used bins in rising order and stops only when the row is full
        # (HIST_ROW_MAX entries); hist_more counts the frames in the bins
        # ABOVE the last one listed. So a measured window always lists bins,
        # and frames may be left out only of a FULL row whose last bin is
        # not already the overflow bin.
        trunc_ok = (len(hist) >= 1 if frames else True) and (
            ev["hist_more"] == 0
            or (len(hist) == HIST_ROW_MAX and hist_ok
                and hist[-1][0] < HIST_BINS - 1))
        if not hist_ok:
            self._err("window %s: malformed histogram" % label)
        elif not trunc_ok:
            self._err("window %s: histogram lists %d bins and leaves %d frames "
                      "out; the device leaves frames out only above a full row "
                      "of %d bins" % (label, len(hist), ev["hist_more"],
                                      HIST_ROW_MAX))
        elif sum(b[1] for b in hist) + ev["hist_more"] != frames:
            self._err("window %s: histogram holds %d frames, the row says %d"
                      % (label, sum(b[1] for b in hist) + ev["hist_more"], frames))
        else:
            for text in stats_problems(frames, ev["hold_ms"], ev["frame_us"],
                                       hist, ev["hist_more"]):
                self._err("window %s: %s" % (label, text))
        if frames < MIN_FRAMES:
            self._err("window %s: only %d frames measured" % (label, frames))
        # The hold ends on the first frame at or past its length (plus the
        # grace for the click triple); one frame short of a stall is the most
        # that can overshoot it.
        hold_max = HOLD_MS + HOLD_GRACE_MS + STALL_US // 1000
        if not HOLD_MS <= ev["hold_ms"] <= hold_max:
            self._err("window %s: hold of %d ms, need %d..%d"
                      % (label, ev["hold_ms"], HOLD_MS, hold_max))
        # p50 / p95 are the upper edge of a 500 us bin, so they may sit up to
        # one bin above the exact maximum.
        if not (p50 <= p95 <= mx + BIN_US and mean <= mx):
            self._err("window %s: frame_us %r is not ordered p50 <= p95 <= max"
                      % (label, ev["frame_us"]))
        if (ev["calls"][0] > ev["calls"][2] or ev["quads"][0] > ev["quads"][2]
                or not ev["calls"][0] <= ev["calls"][1] <= ev["calls"][2]):
            self._err("window %s: draw counts are not ordered min <= mean <= max" % label)
        # The stall watchdog's own bound; no frame-time BUDGET is graded.
        if mx >= STALL_US:
            self._err("window %s: a frame of %d us reached the %d us stall "
                      "watchdog bound" % (label, mx, STALL_US))
        if menu == "ingame":
            if ev["presses"] or ev["clicks"]:
                self._err("window %s: the baseline must have no presses" % label)
        else:
            if ev["clicks"] != CLICKS or ev["presses"] < CLICKS:
                self._err("window %s: %d clicks in %d presses, need the %d-click triple"
                          % (label, ev["clicks"], ev["presses"], CLICKS))
            players = 1 if mode == "full" else 2
            if any(ev["items"][p] < 1 for p in range(players)):
                self._err("window %s: an empty menu was measured (items %r)"
                          % (label, ev["items"]))
            # A container's clicks are real transactions: the server must have
            # accepted at least one per player. (The bag is not held to this:
            # the creative picker's Take is not a window click.)
            if menu in CONTAINERS and any(ev["accepts"][p] < 1
                                          for p in range(players)):
                self._err("window %s: no server-accepted transaction (accepts %r)"
                          % (label, ev["accepts"]))
        self.windows.append({
            "mode": mode, "menu": menu, "views": ev.get("views"),
            "open": ev.get("open"), "frames": frames, "hold_ms": ev["hold_ms"],
            "p50_us": p50, "p95_us": p95, "max_us": mx, "mean_us": mean,
            "fps_mean": round(1e6 / mean, 2) if mean else None,
            "gpu_mean_us": ev["gpu_us"][0], "gpu_max_us": ev["gpu_us"][1],
            "vsync_mean_us": ev["vsync_us"][0], "vsync_max_us": ev["vsync_us"][1],
            "cpu_mean_us": ev["cpu_us"],
            "draw_mean_us": ev["draw_us"][0], "draw_max_us": ev["draw_us"][1],
            "render_mean_us": ev["render_us"], "screen_mean_us": ev["screen_us"],
            "calls": ev["calls"], "quads": ev["quads"], "dlcalls": ev["dlcalls"],
            "srv_rt_mean_us": ev["srv_us"][0], "srv_wt_mean_us": ev["srv_us"][1],
            "mem1_free": ev["mem1"], "items": ev["items"],
            "accepts": ev["accepts"], "presses": ev["presses"],
            "clicks": ev["clicks"], "bin_us": BIN_US, "hist": hist,
            "hist_more": ev["hist_more"],
        })

    def _note_done(self, ev):
        self.done_row = ev
        if len(self.windows) != len(MODES) * len(MENUS) or self.opened is not None:
            self._err("done after %d of %d windows"
                      % (len(self.windows), len(MODES) * len(MENUS)))
        if ev.get("windows") != len(MODES) * len(MENUS):
            self._err("done row counts %r windows" % (ev.get("windows"),))

    def note_profile_done(self, status):
        if self.done is not None:
            self._err("duplicate profile_done")
        self.done = status
        if status != "ok":
            self._err("profile_done status %r" % (status,))

    def complete_error(self):
        if self.errors:
            return "; ".join(self.errors[:6])
        if self.begin is None:
            return "no run_begin row"
        want = self._expect()
        if want is not None:
            return "missing the %s/%s menu window" % want
        if self.split_ready is None:
            return "no split_ready row"
        if self.done_row is None:
            return "no done row"
        if self.done is None:
            return "profile_done missing"
        return None

    def _deltas(self):
        """Each menu's numbers minus the same mode's ingame baseline."""
        out = []
        base = {w["mode"]: w for w in self.windows
                if w.get("menu") == "ingame" and not w.get("malformed")}
        for w in self.windows:
            b = base.get(w["mode"])
            if w.get("malformed") or w["menu"] == "ingame" or b is None:
                continue
            out.append({
                "mode": w["mode"], "menu": w["menu"],
                "d_mean_us": w["mean_us"] - b["mean_us"],
                "d_p95_us": w["p95_us"] - b["p95_us"],
                "d_cpu_us": w["cpu_mean_us"] - b["cpu_mean_us"],
                "d_gpu_us": w["gpu_mean_us"] - b["gpu_mean_us"],
                "d_draw_us": w["draw_mean_us"] - b["draw_mean_us"],
                "d_screen_us": w["screen_mean_us"] - b["screen_mean_us"],
                "d_calls": w["calls"][1] - b["calls"][1],
                "d_quads": w["quads"][1] - b["quads"][1],
                "d_mem1_free": w["mem1_free"][0] - b["mem1_free"][0],
            })
        return out

    def summary(self):
        return {
            "error": self.complete_error(),
            "creative": self.creative,
            "stall_bound_us": STALL_US,
            "budget_graded": False,
            "fixture": ({k: self.begin.get(k) for k in
                         ("host", "chest", "large_chest", "furnace", "dispenser")}
                        if self.begin else None),
            "join_ms": (self.split_ready or {}).get("join_ms"),
            "stale_pane": self.stale_pane,
            "stale_pane_found": bool(self.stale_pane
                                     and any(k != "none" for k in self.stale_pane)),
            "windows": list(self.windows),
            "vs_ingame": self._deltas(),
            "fail": ({k: self.fail_row.get(k) for k in
                      ("reason", "step", "mode", "menu", "views", "open", "items",
                       "window", "host_mode", "screen")}
                     if self.fail_row else None),
            "profile_done": self.done,
        }

    def table(self):
        """The numbers as text lines (the collector logs them)."""
        lines = []
        if self.stale_pane and any(k != "none" for k in self.stale_pane):
            lines.append("NOTE: a menu was already up in a pane when the split "
                         "appeared (stale_pane %r); the robot closed it. That "
                         "is a product finding, not part of this measurement."
                         % (self.stale_pane,))
        lines += ["mode   menu          frames  p50us  p95us   maxus  meanus"
                  "  gpu_us  vsy_us  cpu_us  draw_us  calls  quads  mem1_free"]
        for w in self.windows:
            if w.get("malformed"):
                lines.append("%-6s %-12s  (malformed row)" % (w["mode"], w["menu"]))
                continue
            lines.append("%-6s %-12s %7d %6d %6d %7d %7d %7d %7d %7d %8d %6d %6d %10d"
                         % (w["mode"], w["menu"], w["frames"], w["p50_us"],
                            w["p95_us"], w["max_us"], w["mean_us"],
                            w["gpu_mean_us"], w["vsync_mean_us"],
                            w["cpu_mean_us"], w["draw_mean_us"], w["calls"][1],
                            w["quads"][1], w["mem1_free"][0]))
        return lines


def sample_window(seq, run_id, mode, menu, creative=False, frame=16700):
    """One well-formed `window` row (tests and docs)."""
    kind = expected_open(menu, creative)
    frames = 720
    return {"event": EVENT, "schema": 1, "run_id": run_id, "seq": seq,
            "marker": "window", "ms": 1000 * seq, "mode": mode, "menu": menu,
            "views": 1 if mode == "full" else 2,
            "open": [kind, "none" if mode == "full" else kind],
            "frames": frames, "hold_ms": 12016,
            "frame_us": [17000, 17000, frame + 250, frame],
            "gpu_us": [900, 2100], "vsync_us": [6000, 9000], "cpu_us": frame - 6900,
            "draw_us": [4200, 5200], "render_us": 2500, "screen_us": 400,
            "calls": [150, 151, 153], "quads": [380, 385, 390], "dlcalls": 64,
            "srv_us": [650, 820],
            "mem1": [2400000, 2400000], "items": [35, 0 if mode == "full" else 35],
            "accepts": ([0, 0] if menu not in CONTAINERS
                        else [3, 0] if mode == "full" else [3, 3]),
            "presses": 0 if menu == "ingame" else 48,
            "clicks": 0 if menu == "ingame" else 3,
            "bin_us": BIN_US, "hist": [[33, frames]], "hist_more": 0}


def sample_run(run_id="r1", creative=False):
    """A complete PASS tape as event dicts (tests and docs)."""
    rows = []

    def add(marker, mode, menu, **more):
        rows.append(dict({"event": EVENT, "schema": 1, "run_id": run_id,
                          "seq": len(rows) + 1, "marker": marker,
                          "ms": 1000 * (len(rows) + 1), "mode": mode,
                          "menu": menu}, **more))

    add("run_begin", "full", "ingame", creative=creative, hold_ms=HOLD_MS,
        settle_ms=500, bin_us=BIN_US, host=[0, 5, 0], chest=[-2, 4, 3],
        large_chest=[2, 4, 3], furnace=[0, 4, 3], dispenser=[-3, 4, 3],
        items=[35, 0])
    for mode in MODES:
        if mode == "split":
            add("split_ready", "split", "ingame", join_ms=900, views=2,
                items=[35, 35], stale_pane=["none", "none"])
        for menu in MENUS:
            kind = expected_open(menu, creative)
            add("open", mode, menu, views=1 if mode == "full" else 2,
                open=[kind, "none" if mode == "full" else kind],
                items=[35, 0 if mode == "full" else 35])
            rows.append(sample_window(len(rows) + 1, run_id, mode, menu, creative))
    add("done", "split", "dispenser", windows=12)
    return rows
