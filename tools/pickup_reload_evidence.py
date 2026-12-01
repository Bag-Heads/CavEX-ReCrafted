"""pickup_reload_3m (PICKUP-WII-ROW) collector contract; imported by the Wii
collector. The real-Wii row for PICKUP-CHUNK: a ground stack picked up with NO
block edit must not come back after a power cut that follows an autosave.

The device (source/network/server_local.c server_local_pickup_row, test
profile builds only) sends one raw row every CADENCE (32) server ticks,
{"event":"pickup_row","v":[wt,sp,inv,gnd,he,mod,lst,ew,pw,us],"lvl":"..."}
(an array, not keys: the TEST .dol sits at its size ceiling):

  pickup_row  wt   world time (low 32 bits)
              sp   world time + 1 at which THIS session spawned the test
                   stack (N x ITEM_ID at the standing player), 0 = none: only
                   a fresh world (world time < FRESH_WORLD_TICKS) spawns
              inv  count of ITEM_ID in the player's inventory
              gnd  count of ITEM_ID in ground item entities
              he   the player's chunk: sticky has_entities
              mod  the player's chunk: bit 0 modified (a block change, or a
                   failed publication re-dirtied), bit 1 save pending (the
                   record is written but the on-disk region index does not
                   name it yet). 0 = clean AND durably published
              lst  the player's chunk: Beta lastSaveTime (low 32 bits)
              ew   autosave-sweep writes of chunks with NO block change
                   (the writes PICKUP-CHUNK added), this session
              pw   those of the player's chunk
              us   slowest such write (cumulative maximum), microseconds
              lvl  the world's path on the card

The device decides nothing. Rows must be CONTIGUOUS: consecutive rows are
exactly CADENCE ticks of world time apart; a gap (a dropped row) fails the leg,
because the missing rows could hide a state this contract refuses.

TWO collector runs make the row:

CUT LEG (--pickup-cut; fresh world). In order: the stack lies on the ground
(gnd N, inv 0); the player's chunk is saved WITH it and that record is durable
(mod 0, lst >= sp, he 1 = the save wrote a live entity: the disk now holds the
stack, so a dup is possible; he 0 means the stack lies in another chunk); the
production pickup takes it (inv N, gnd 0) with no block change (mod bit 0
clear); a later autosave sweep writes that chunk entity-only (pw rises) and
that write is durable too (mod 0). Then the collector runs the rig's fixed
pickup_hard_cycle (mains cut; no Save and quit; never an arbitrary command) with
--receipt, and the cut is certified ONLY by that Shelly receipt
(validate_receipt): the plug's own status samples, timestamped, show the
output OFF with ~0 W for >= MIN_OFF_S seconds without a gap and then ON, for
THIS run id. A helper that could not be launched, a missing or malformed
receipt or a shorter OFF interval FAILS the leg by name; silence, a socket
error or an exit code never certify anything. On top of the receipt the
console must also be silent (a profile_done, an orderly socket close or any
later line refutes the cut). The receipt is stored in this leg's PASS.json,
which is NOT the row verdict; it is the reload leg's input.

RELOAD LEG (--pickup-cut-result <cut leg PASS.json>; the same world reloaded
with --cw-autoload-name). PASS needs ALL of: the cut leg's artifact is a PASS
of this profile (status, profile, build id), its summary complete (the
Shelly receipt, validated again here against the cut leg's run id, >= 1
durable entity-only write of the pickup chunk after the
pickup, no save_fail); a FRESH BOOT of the SAME build: this run's own "boot"
event, a run id different from the cut leg's, the same build id, and the
console clock at least MIN_OFF_MS past the cut leg's last heartbeat (the
heartbeat's up_ms is RTC-based on the Wii, it never resets, so the reset is
shown by the new process + the clock gap; hard_cycle itself keeps the mains
off 10 s); the same world folder; no stack spawned again (sp 0) and a world
time newer than the cut leg's last on-the-ground row (level.dat is not from
before the pickup); EVERY row inv == N and gnd == 0 (dup: more than N in all,
e.g. the standing player re-collects the saved stack -> 2N; loss: fewer) over
>= SETTLE_TICKS of world time; no save_fail; profile_done "ok".
"""
import re
import math

PROFILE = "pickup_reload_3m"
N = 37           # PICKUP_ROW_N, source/game/test_profiles.h
ITEM_ID = 264    # PICKUP_ROW_ID (ITEM_DIAMOND)
FRESH_WORLD_TICKS = 500
SETTLE_TICKS = 600  # 30 s of world time after the reload
CADENCE = 32        # ticks between rows (server_local_pickup_row: ticks & 31)
MIN_OFF_MS = 10000  # tools/wii_power_ble.py hard_cycle keeps the mains off 10 s
MIN_OFF_S = 10.0    # the receipt must SHOW that interval
OFF_MAX_W = 1.0     # "near zero" for the plug's apower while off
OFF_MAX_GAP_S = 3.0  # hard_cycle samples every 1 s; a longer hole proves nothing
INT_KEYS = ("wt", "sp", "inv", "gnd", "he", "mod", "lst", "ew", "pw", "us")
# The ONLY command the cut leg may run, relative to the collector's own tools/.
CUT_HELPER = "wii_power_ble.py"
CUT_ACTION = "pickup_hard_cycle"


def _world(path):
    return re.split(r"[/\\]", path)[-1] if isinstance(path, str) else None


def validate_receipt(r, run_id=None):
    """Only a completed pickup-only receipt with bounded, finite observations
    can certify a cut. A request overlapping ON is never an OFF observation.
    """
    def num(x):
        try:
            return type(x) in (int, float) and math.isfinite(x)
        except OverflowError:
            return False
    if type(r) is not dict or not r:
        return "no Shelly receipt"
    if r.get("schema") != 1 or r.get("action") != CUT_ACTION:
        return "Shelly receipt is not a schema-1 pickup_hard_cycle receipt"
    if run_id is not None and r.get("run_id") != run_id:
        return ("Shelly receipt is for run %r, not %r" % (r.get("run_id"), run_id))
    if r.get("completed") is not True or type(r.get("errors")) is not list:
        return "Shelly receipt incomplete (recovery not completed)"
    if r["errors"]:
        return "Shelly receipt observation/recovery errors: %s" % r["errors"]
    samples = r.get("samples")
    if (type(samples) is not list or not num(r.get("off_set_t"))
            or any(type(x) is not dict or not num(x.get("t"))
                   or not num(x.get("request_t")) or not num(x.get("wall"))
                   or type(x.get("output")) is not bool or not num(x.get("apower"))
                   or x["apower"] < 0 or type(x.get("raw")) is not dict
                   for x in samples)):
        return "Shelly receipt malformed or incomplete (no off command / samples)"
    if any(b["t"] < a["t"] for a, b in zip(samples, samples[1:])):
        return "Shelly receipt timestamps go backwards"
    if not num(r.get("on_set_t")):
        return "Shelly receipt has no power-on (the cycle did not complete)"
    bounds = [r.get(k) for k in ("off_request_t", "off_set_t", "on_request_t",
                                "on_set_t", "press_attempt_t", "press_done_t")]
    if (not all(num(x) for x in bounds)
            or any(b < a for a, b in zip(bounds, bounds[1:]))
            or any(x["request_t"] > x["t"] for x in samples)
            or any(b["request_t"] < a["t"] for a, b in zip(samples, samples[1:]))):
        return "Shelly receipt malformed control/request/response bounds"
    off = [x for x in samples
           if r["off_set_t"] <= x["request_t"] <= x["t"] < r["on_request_t"]]
    while off and off[0]["output"]:   # the plug may answer once before it switched
        off = off[1:]
    if len(off) < 2:
        return "Shelly receipt shows no OFF interval"
    bad = [x for x in off if x["output"] or x["apower"] > OFF_MAX_W]
    if bad:
        return ("Shelly receipt: the plug was not off for the whole interval "
                "(output %s, %.1f W at t=%.1f)"
                % ("ON" if bad[0]["output"] else "off", bad[0]["apower"], bad[0]["t"]))
    # Response completion to next request is the unobserved interval. Using
    # response-to-response gaps also bounds slow individual requests.
    if any(b["t"] - a["t"] > OFF_MAX_GAP_S for a, b in zip(off, off[1:])):
        return "Shelly receipt has a hole in its OFF samples"
    # Conservative span: the first response may only reflect its completion;
    # the last status may have been captured as early as its request.
    span = off[-1]["request_t"] - off[0]["t"]
    if span < MIN_OFF_S:
        return ("Shelly receipt: OFF observed for %.1f s, need >= %.0f s"
                % (span, MIN_OFF_S))
    after = [x for x in samples if x["request_t"] >= r["on_set_t"]]
    if not after or not after[-1]["output"]:
        return "Shelly receipt does not show the plug ON again"
    if any(type(x["raw"].get("output")) is not bool
           or not num(x["raw"].get("apower"))
           or x["raw"]["output"] != x["output"]
           or x["raw"]["apower"] != x["apower"] for x in samples):
        return "Shelly receipt malformed raw status evidence"
    return None


def receipt_off_seconds(r):
    try:
        off = [x for x in r["samples"] if r["off_set_t"] <= x["request_t"]
               <= x["t"] < r["on_request_t"] and not x["output"]]
        return round(off[-1]["request_t"] - off[0]["t"], 3)
    except (KeyError, IndexError, TypeError):
        return None


class PickupReloadEvidence:
    def __init__(self, run_id=None, cut_result=None, usage_error=None):
        self.run_id = run_id
        self.leg = "cut" if cut_result is None else "reload"
        self.artifact = cut_result
        self.cut = (cut_result.get("pickup_reload")
                    if type(cut_result) is dict else None)
        self.errors = []
        self.rows = 0
        self.last = None
        self.first = None
        self.world = None
        self.sp = 0
        self.saved_on_ground_wt = None
        self.ground_last_wt = None
        self.picked = None        # the first row with the stack in the inventory
        self.ready = None         # first durable row with pw above the pickup row's
        self.bursts = []          # entity-only writes per sweep (ew rises)
        self._rising = False
        self.cut_started = False
        self.cut_issued = False   # CERTIFIED: valid Shelly receipt + silent console
        self.cut_receipt = None   # the receipt, valid or not, as read
        self.cut_receipt_ok = False
        self.cut_detail = None
        self.cut_silence_s = None
        self.last_up_ms = None    # the last heartbeat's console clock
        self.first_up_ms = None
        self.build_id = None
        self.boot_seen = False
        self.save_fail = 0
        self.done = None
        self.verdict = None
        if usage_error:
            self._err(usage_error)
        if self.leg == "reload":
            self._check_cut_result()

    def _err(self, msg):
        if msg not in self.errors:
            self.errors.append(msg)

    def _check_cut_result(self):
        a, c = self.artifact, self.cut
        if type(a) is not dict or not a:
            self._err("cut leg artifact missing or unreadable")
            return
        if a.get("status") != "PASS":
            self._err("cut leg artifact is not a PASS (status %r)" % a.get("status"))
        if a.get("profile") != PROFILE:
            self._err("cut leg artifact is for profile %r" % a.get("profile"))
        hb = a.get("last_heartbeat")
        if (type(hb) is not dict or not isinstance(hb.get("build_id"), str)
                or not hb["build_id"]):
            self._err("cut leg artifact names no build id")
        if not isinstance(a.get("run_id"), str) or not a["run_id"]:
            self._err("cut leg artifact names no run id")
        elif self.run_id is not None and a["run_id"] == self.run_id:
            self._err("reload leg reuses the cut leg's run id (not a new boot)")
        if (type(c) is not dict or c.get("leg") != "cut"
                or any(type(c.get(k)) is not int for k in
                       ("n", "ground_last_wt", "picked_wt", "cut_wt",
                        "pickup_chunk_entity_writes_after_pickup", "last_up_ms"))
                or not isinstance(c.get("world"), str) or not c["world"]):
            self._err("cut leg result missing or malformed")
            return
        if c["n"] != N:
            self._err("cut leg stack size %s, contract %d" % (c["n"], N))
        if c.get("cut_issued") is not True:
            self._err("cut leg certified no power cut")
        problem = validate_receipt(c.get("cut_receipt"), a.get("run_id"))
        if problem:
            self._err("cut leg: " + problem)
        if c["pickup_chunk_entity_writes_after_pickup"] < 1:
            self._err("cut leg: no entity-only write of the pickup chunk")
        if c.get("save_fail"):
            self._err("cut leg save_fail %s" % c.get("save_fail"))
        if c.get("error"):
            self._err("cut leg did not pass: %s" % c["error"])

    # ---- boot / heartbeat --------------------------------------------------
    def note_boot(self, ev):
        if self.run_id is None or ev.get("run_id") == self.run_id:
            self.boot_seen = True

    def note_heartbeat(self, ev):
        up, build = ev.get("up_ms"), ev.get("build_id")
        if type(up) is int:
            self.last_up_ms = up
        if self.first_up_ms is not None or self.leg != "reload":
            if self.first_up_ms is None and type(up) is int:
                self.first_up_ms = up
            return
        self.first_up_ms = up if type(up) is int else -1
        self.build_id = build
        a, c = self.artifact, self.cut
        want = ((a.get("last_heartbeat") or {}).get("build_id")
                if type(a) is dict and type(a.get("last_heartbeat")) is dict
                else None)
        if want and build != want:
            self._err("reload leg build %r is not the cut leg's %r" % (build, want))
        if type(c) is dict and type(c.get("last_up_ms")) is int:
            if type(up) is not int or up - c["last_up_ms"] < MIN_OFF_MS:
                self._err("console clock is %s ms past the cut leg's last "
                          "heartbeat; a hard cycle needs >= %d (no power-off "
                          "gap shown)"
                          % (up - c["last_up_ms"] if type(up) is int else "?",
                             MIN_OFF_MS))

    # ---- rows ------------------------------------------------------------
    def note(self, ev):
        if ev.get("event") != "pickup_row":
            return
        if self.run_id is not None and ev.get("run_id") not in (None, self.run_id):
            self._err("run_id mismatch on pickup_row")
            return
        v = ev.get("v")
        if (type(v) is not list or len(v) != len(INT_KEYS)
                or any(type(x) is not int or x < 0 for x in v)
                or not isinstance(ev.get("lvl"), str) or not ev["lvl"]):
            self._err("malformed pickup_row")
            return
        ev = dict(zip(INT_KEYS, v), lvl=ev["lvl"])
        if self.last is not None and ev["wt"] < self.last["wt"]:
            self._err("pickup_row world time went backwards (%d -> %d)"
                      % (self.last["wt"], ev["wt"]))
            return
        if self.last is not None and ev["wt"] - self.last["wt"] != CADENCE:
            self._err("pickup_row gap: %d ticks between rows at world time "
                      "%d (cadence %d): rows are missing"
                      % (ev["wt"] - self.last["wt"], ev["wt"], CADENCE))
            return
        world = _world(ev["lvl"])
        if self.world is None:
            self.world = world
        elif world != self.world:
            self._err("world folder changed mid-run (%s -> %s)"
                      % (self.world, world))
        if self.last is not None:
            rose = ev["ew"] - self.last["ew"]
            if (rose < 0 or ev["pw"] < self.last["pw"]
                    or ev["us"] < self.last["us"]):
                self._err("sweep write counters went backwards")
            elif rose:
                if self._rising:
                    self.bursts[-1] += rose
                else:
                    self.bursts.append(rose)
            self._rising = rose > 0
        elif ev["ew"]:
            self.bursts.append(ev["ew"])
            self._rising = True
        if self.first is None:
            self.first = ev
        self.rows += 1
        if self.leg == "cut":
            self._note_cut_leg(ev)
        else:
            self._note_reload_leg(ev)
        self.last = ev

    def _note_cut_leg(self, ev):
        if not ev["sp"]:
            self._err("no test stack spawned (first row at world time %d; "
                      "only a fresh world, < %d, spawns one)"
                      % (self.first["wt"], FRESH_WORLD_TICKS))
            return
        if self.sp and ev["sp"] != self.sp:
            self._err("the test stack was spawned twice")
        self.sp = ev["sp"]
        counts = (ev["inv"], ev["gnd"])
        if counts == (0, N):
            if self.picked is not None:
                self._err("the stack is back on the ground after the pickup")
                return
            self.ground_last_wt = ev["wt"]
            if (self.saved_on_ground_wt is None and not ev["mod"]
                    and ev["he"] and ev["lst"] >= ev["sp"]):
                self.saved_on_ground_wt = ev["wt"]
        elif counts == (N, 0):
            if self.picked is None:
                if self.saved_on_ground_wt is None:
                    self._err("picked up before the chunk was durably saved "
                              "with the stack on the ground (nothing to "
                              "duplicate)")
                    return
                self.picked = ev
            if ev["mod"] & 1:
                self._err("block change in the pickup chunk after the pickup "
                          "(mod %d): its write is not entity-only evidence"
                          % ev["mod"])
            elif (self.ready is None and ev["pw"] > self.picked["pw"]
                  and not ev["mod"]):
                self.ready = ev
        else:
            self._err("unexpected counts inv %d ground %d (stack %d)"
                      % (ev["inv"], ev["gnd"], N))

    def _note_reload_leg(self, ev):
        if type(self.cut) is dict and isinstance(self.cut.get("world"), str):
            if self.world != self.cut["world"]:
                self._err("reloaded world %s, the cut leg used %s"
                          % (self.world, self.cut["world"]))
            if (self.rows == 1 and type(self.cut.get("ground_last_wt")) is int
                    and ev["wt"] <= self.cut["ground_last_wt"]):
                self._err("reloaded world time %d is older than the pickup "
                          "(stack still on the ground at %d): level.dat is "
                          "from before the pickup"
                          % (ev["wt"], self.cut["ground_last_wt"]))
        if ev["sp"]:
            self._err("world rolled back to before the drop: the device "
                      "spawned the stack again (sp %d)" % ev["sp"])
            return
        total = ev["inv"] + ev["gnd"]
        if total > N:
            self.verdict = "dup"
            self._err("DUP: inventory %d + ground %d after the reload "
                      "(expected %d + 0)" % (ev["inv"], ev["gnd"], N))
        elif total < N:
            self.verdict = self.verdict or "loss"
            self._err("LOSS: inventory %d + ground %d after the reload "
                      "(expected %d + 0)" % (ev["inv"], ev["gnd"], N))
        elif ev["gnd"]:
            self.verdict = self.verdict or "not_picked_up"
            self._err("the stack is on the ground after the reload "
                      "(inventory %d, ground %d): level.dat and the chunk "
                      "disagree with the cut leg" % (ev["inv"], ev["gnd"]))

    # ---- the cut ----------------------------------------------------------
    def cut_due(self):
        """True (until the cut starts) once the cut condition holds and nothing failed."""
        return (self.leg == "cut" and self.ready is not None
                and not self.cut_started and not self.errors
                and not self.save_fail and self.done is None)

    def note_cut_started(self, detail="", receipt=None, launched=True, helper_ok=True):
        """The fixed hard-cycle command was run. ONLY its Shelly receipt can
        certify the cut; a launch failure or a bad receipt fails the leg now."""
        self.cut_started = True
        self.cut_detail = detail
        self.cut_receipt = receipt if type(receipt) is dict else None
        if not launched:
            self._err("power cut not certified: the hard_cycle helper could "
                      "not be launched (%s)" % detail)
            return
        if not helper_ok:
            self._err("power cut not certified: pickup_hard_cycle helper failed (%s)" % detail)
            return
        problem = validate_receipt(receipt, self.run_id)
        if problem:
            self._err("power cut not certified: %s (%s)" % (problem, detail))
        else:
            self.cut_receipt_ok = True

    def cut_pending(self):
        return (self.cut_started and self.cut_receipt_ok
                and not self.cut_issued and not self.errors)

    def note_cut_certified(self, silence_s, how="silence"):
        """Receipt valid AND the console silent: the cut happened. Without a
        valid receipt this certifies nothing, whatever the stream did."""
        if self.cut_started and self.cut_receipt_ok and not self.errors:
            self.cut_issued = True
            self.cut_silence_s = round(float(silence_s), 3)
            self.cut_detail = ("%s; Shelly receipt OFF %.1f s; console %s"
                               % (self.cut_detail or "",
                                  receipt_off_seconds(self.cut_receipt) or 0.0, how))

    def note_cut_refuted(self, reason):
        self.cut_issued = False
        self._err("power cut not certified: %s" % reason)

    def note_save_fail(self, n):
        self.save_fail = max(self.save_fail, int(n or 0))

    def note_profile_done(self, status):
        if self.done is not None:
            self._err("duplicate profile_done")
        self.done = status
        if self.leg == "cut":
            self.cut_issued = False
            self._err("the device finished (profile_done %s; it saves on exit)"
                      "%s" % (status, " after the power cut command: the "
                              "console did not lose power" if self.cut_started
                              else " before any power cut"))
        elif status != "ok":
            self._err("profile_done status %s" % status)

    def settle_ticks(self):
        if self.first is None or self.last is None:
            return 0
        return self.last["wt"] - self.first["wt"]

    def _cut_state(self):
        if self.saved_on_ground_wt is None:
            return "the chunk was never durably saved with the stack on the ground"
        if self.picked is None:
            return "the stack was never picked up"
        return ("the pickup chunk was never durably written after the pickup "
                "(pw %d, mod %d at world time %d)"
                % (self.last["pw"], self.last["mod"], self.last["wt"]))

    def complete_error(self):
        if self.save_fail:
            return "save_fail_n %d during the run" % self.save_fail
        if self.errors:
            if self.leg == "cut" and self.done is not None and self.ready is None \
                    and self.rows and self.sp and len(self.errors) == 1:
                return ("power cut condition not reached: %s; %s"
                        % (self._cut_state(), self.errors[0]))
            return "; ".join(self.errors[:6])
        if not self.rows:
            return "no pickup_row (driver not armed, or not a test-profile build)"
        if self.leg == "cut":
            if self.cut_issued:
                return None
            if self.cut_started and not self.cut_receipt_ok:
                return "power cut not certified: no valid Shelly receipt"
            if self.cut_started:
                return "power cut command run but not certified (console never went silent)"
            if self.ready is not None:
                return "cut condition met but no power cut was run"
            return "power cut condition not reached: %s" % self._cut_state()
        if not self.boot_seen:
            return "no boot event of this run (a fresh boot is not shown)"
        if self.first_up_ms is None:
            return "no heartbeat (build and console clock not shown)"
        if self.settle_ticks() < SETTLE_TICKS:
            return ("settle window %d ticks after the reload, need %d"
                    % (self.settle_ticks(), SETTLE_TICKS))
        if self.done is None:
            return "profile_done missing"
        return None

    def summary(self):
        last = self.last or {}
        out = {"leg": self.leg, "n": N, "item_id": ITEM_ID, "world": self.world,
               "rows": self.rows, "save_fail": self.save_fail,
               "entity_only_writes": last.get("ew"),
               "entity_only_writes_per_sweep": list(self.bursts),
               "entity_only_write_max_us": last.get("us"),
               "profile_done": self.done, "error": self.complete_error()}
        if self.leg == "cut":
            picked = self.picked or {}
            ready = self.ready or {}
            out.update({
                "spawn_wt": self.sp - 1 if self.sp else None,
                "saved_on_ground_wt": self.saved_on_ground_wt,
                "ground_last_wt": self.ground_last_wt,
                "picked_wt": picked.get("wt"),
                "cut_wt": ready.get("wt"),
                "last_row_wt": last.get("wt"),
                "pickup_chunk_entity_writes_after_pickup":
                    (ready["pw"] - picked["pw"]) if ready else 0,
                "chunk_at_cut": ({k: ready[k] for k in ("he", "mod", "lst")}
                                 if ready else None),
                "cut_issued": self.cut_issued, "cut_detail": self.cut_detail,
                "cut_silence_s": self.cut_silence_s,
                "cut_receipt": self.cut_receipt,
                "cut_receipt_off_s": (receipt_off_seconds(self.cut_receipt)
                                      if self.cut_receipt_ok else None),
                "last_up_ms": self.last_up_ms})
        else:
            cut = self.cut if type(self.cut) is dict else None
            out.update({
                "inv": last.get("inv"), "ground": last.get("gnd"),
                "first_wt": (self.first or {}).get("wt"),
                "settle_ticks": self.settle_ticks(),
                "chunk_after_reload": ({k: self.first[k] for k in
                                        ("he", "mod", "lst")}
                                       if self.first else None),
                "fresh_boot": {
                    "boot_event": self.boot_seen, "build_id": self.build_id,
                    "first_up_ms": self.first_up_ms,
                    "clock_gap_ms": (self.first_up_ms - cut["last_up_ms"]
                                     if cut and type(cut.get("last_up_ms")) is int
                                     and type(self.first_up_ms) is int else None)},
                "verdict": ("ok" if out["error"] is None
                            else self.verdict or "invalid"),
                "cut": cut})
        return out


def load_cut_result(path):
    """The cut leg's whole PASS.json ({} if unusable): the reload leg checks
    its status, profile, run id and build id as well as its evidence block."""
    import json
    try:
        with open(path, encoding="utf-8-sig") as f:
            data = json.load(f)
    except (OSError, ValueError):
        return {}
    return data if isinstance(data, dict) else {}
