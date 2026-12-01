"""TEL128: a TCP pull stream that stalls, then resumes on ONE reconnect, is FAIL.

c7_walk (far_walk_6m, ed6e3d6_11.07): the Wii->PC stream stopped mid-line,
the collector judged it stale after 5 s and closed, and the Wii (seeing
-ENOTCONN) quiesced forever. With the fix the collector reconnects once and
the device re-accepts; the resumed stream proves the console was alive, but
the run keeps a hole in its evidence, so it is labelled telemetry_link_lost
and is never a PASS. When the reconnect delivers nothing the ordinary stale
class stands.

Real loopback sockets and the real clock (the stall is a real 6 s). The
fixture is the recorded 502eea93 tape. --collector PATH runs the same checks
against another copy of the collector (the RED demonstration on HEAD).
"""
import argparse
import importlib.util
import json
from pathlib import Path
import socket
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[1]
FIXTURE = ROOT / "tests/fixtures/teldeath2_502eea93.ndjson"
STALL_S = 6.0


def load_collector(path: Path):
    sys.path.insert(0, str(ROOT / "tools"))
    spec = importlib.util.spec_from_file_location("tel128_collector", path)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


class FakeWii(threading.Thread):
    """Listener that plays the device side: first stream, stall, re-accept."""

    def __init__(self, first, partial, resumed):
        super().__init__(daemon=True)
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(2)
        self.listener.settimeout(30)
        self.port = self.listener.getsockname()[1]
        self.first, self.partial, self.resumed = first, partial, resumed
        self.accepts = 0
        self.first_closed_by_host_after = None
        self.error = None

    def run(self):
        try:
            conn, _ = self.listener.accept()
            self.accepts += 1
            conn.sendall(b"".join(self.first) + self.partial)
            stall_at = time.monotonic()
            # Stall: nothing more on this stream. The host must give up on it.
            conn.settimeout(STALL_S + 10)
            try:
                rest = conn.recv(1)
            except OSError:
                rest = b""
            if rest == b"":
                self.first_closed_by_host_after = time.monotonic() - stall_at
            conn.close()
            conn2, _ = self.listener.accept()
            self.accepts += 1
            wait = STALL_S - (time.monotonic() - stall_at)
            if wait > 0:
                time.sleep(wait)
            if self.resumed:
                conn2.sendall(b"".join(self.resumed))
            # Keep the second stream open (the host decides when it is done).
            conn2.settimeout(30)
            try:
                while conn2.recv(4096):
                    pass
            except OSError:
                pass
            conn2.close()
        except Exception as exc:  # surfaced by the main thread
            self.error = exc
        finally:
            self.listener.close()


def run_case(collector, resumed: bool, freeze: bool = False):
    rows = FIXTURE.read_bytes().splitlines(keepends=True)
    first = rows[:21]               # boot + heartbeats tick 0..19
    partial = rows[21][:1024]       # tick 20 heartbeat cut mid-line (like hb 81)
    tail = rows[26:41] if resumed else []  # ticks 25..39 after the hole
    if freeze:
        # Keep the recorded socket tape, overlay the two device-clock/FPS
        # observations from the focused travel-freeze fixture.
        sample = [json.loads(line) for line in
                  (ROOT / "tests/fixtures/telemetry/travel_main_freeze.ndjson").read_text().splitlines()]
        for stream, index, observation in ((first, -1, sample[0]), (tail, 0, sample[1])):
            event = json.loads(stream[index])
            event.update(up_ms=observation["up_ms"], wf=observation["wf"])
            stream[index] = (json.dumps(event) + "\n").encode()
    wii = FakeWii(first, partial, tail)
    wii.start()
    with tempfile.TemporaryDirectory() as td:
        out = Path(td)
        run_id = json.loads(rows[0])["run_id"]
        args = collector._selftest_args(
            out, run_id, "split_anchor_6m", expected_build="502eea9_09.06",
            connect_timeout=5, tcp_connect_host="127.0.0.1",
            tcp_connect_port=wii.port)
        started = time.monotonic()
        rc = collector.run_tcp_pull(args)
        elapsed = time.monotonic() - started
        assert rc != 0
        assert not (out / "PASS.json").exists(), "a link stall must never PASS"
        report = json.loads((out / "FAIL.json").read_text())
        summary = (out / "summary.md").read_text()
        lost = report.get("telemetry_link_lost")
        assert lost is not None, ("no reconnect", report.get("failure_class"))
        wii.join(timeout=30)
        assert wii.error is None, wii.error
        assert wii.accepts == 2 and lost["reconnected"] is True
        assert wii.first_closed_by_host_after is not None
        assert lost["last_tick"] == 19 and lost["hb_count"] == 20
        assert lost["dropped_partial_bytes"] == 1024
        assert lost["stall_s"] >= 4.0
        # LINK-PROBE: the fake Wii sent nothing after the partial line, so the
        # one peek before close sees 0 bytes (the "never delivered" answer),
        # and the collector loop kept polling through the silence.
        probe = lost["probe"]
        assert probe["bytes_available"] == 0 and probe["eof"] is False, probe
        assert probe["error"] is None and probe["head"] is None, probe
        assert probe["since_last_byte_s"] >= 4.0, probe
        assert probe["recv_polls_since_rx"] >= 8, probe
        assert 0.0 <= probe["worst_loop_gap_since_rx_s"] < 1.0, probe
        assert json.loads((out / "link-probe.json").read_text()) == probe
        wire = (out / "telemetry-wire.bin").read_bytes()
        assert wire == b"".join(first) + partial  # first stream kept exact
        if resumed:
            expected = "main_loop_freeze" if freeze else "telemetry_link_lost"
            assert report["failure_class"] == expected, report["failure_class"]
            assert report["status"] == "FAIL"
            assert lost["resumed"] is True and lost["tick_advanced"] is True
            assert lost["resumed_tick"] == 25
            assert report["heartbeats"] == 21  # 20 before + the resuming beat
            assert (out / "telemetry-wire-reconnect.bin").read_bytes().startswith(tail[0])
            assert ("main loop freeze" if freeze else "telemetry link lost") in report["reason"]
            if freeze:
                assert lost["device_gap_ms"] == 5464
            assert STALL_S <= elapsed < STALL_S + 10
        else:
            assert report["failure_class"] == "heartbeat_stale_after_start", report["failure_class"]
            assert lost["resumed"] is False
            assert report["heartbeats"] == 20
        assert ("main_loop_freeze" if freeze else "telemetry_link_lost") in summary or not resumed
    return report, lost, elapsed


def probe_cases(collector):
    """LINK-PROBE unit cases on real socket pairs: 0 bytes, >0 bytes (peek
    consumes nothing), peer EOF, and a socket whose recv fails."""
    a, b = socket.socketpair()
    try:
        a.settimeout(0.25)
        now = time.monotonic()
        p = collector.link_probe(a, now, now - 5.0, 0.01, 0.002, 20)
        assert p["bytes_available"] == 0 and not p["eof"] and p["error"] is None, p
        assert p["since_last_byte_s"] == 5.0 and p["recv_polls_since_rx"] == 20, p
        assert p["worst_loop_gap_s"] == 0.01 and p["worst_loop_gap_since_rx_s"] == 0.002, p
        assert isinstance(p["so_rcvbuf"], int) and p["so_rcvbuf"] > 0, p
        assert a.gettimeout() == 0.25  # timeout restored
        payload = b'{"event":"heartbeat","tick":26}\n' * 3
        b.sendall(payload)
        deadline = time.monotonic() + 5
        while True:
            p = collector.link_probe(a, time.monotonic(), now, 0.0, 0.0, 0)
            if p["bytes_available"] == len(payload) or time.monotonic() > deadline:
                break
            time.sleep(0.01)
        assert p["bytes_available"] == len(payload) and not p["peek_capped"], p
        assert p["head"].startswith('{"event":"heartbeat","tick":26}'), p
        assert a.gettimeout() == 0.25
        got = b""
        while len(got) < len(payload):
            got += a.recv(4096)
        assert got == payload  # the peek consumed nothing
        b.shutdown(socket.SHUT_WR)
        deadline = time.monotonic() + 5
        while True:
            p = collector.link_probe(a, time.monotonic(), now, 0.0, 0.0, 0)
            if p["eof"] or time.monotonic() > deadline:
                break
            time.sleep(0.01)
        assert p["eof"] is True and p["bytes_available"] == 0, p
    finally:
        a.close()
        b.close()

    class Broken:
        def getsockopt(self, *a):
            raise OSError("no opt")

        def gettimeout(self):
            return 0.25

        def setblocking(self, flag):
            pass

        def recv(self, n, flags=0):
            raise ConnectionResetError("reset")

        def settimeout(self, t):
            pass

    p = collector.link_probe(Broken(), 10.0, 4.0, 0.0, 0.0, 3)
    assert p["bytes_available"] is None and "ConnectionResetError" in p["error"], p
    assert p["so_rcvbuf"] is None and "so_rcvbuf_error" in p, p
    print("PASS link_probe: 0 bytes / >0 bytes (not consumed) / eof / recv error")


def paused_tick_case(collector):
    """LINK-PROBE r2 (Sol R60): a 6 s pause OUTSIDE recv, just before the
    c.tick() that fires the stale rule, must show in both worst-gap fields
    (the reconnect runs before the next recv, so only the open gap sees it).
    Socket and clock doubles; the fixture rows are the recorded tape."""
    from unittest.mock import patch
    rows = FIXTURE.read_bytes().splitlines(keepends=True)[:21]
    clock = {"now": 100.0, "silent": False, "paused": False}

    class First:
        def __init__(self):
            self.rows = iter(rows)

        def __enter__(self):
            return self

        def __exit__(self, *a):
            pass

        def settimeout(self, t):
            pass

        def gettimeout(self):
            return 0.25

        def setblocking(self, flag):
            pass

        def close(self):
            pass

        def recv(self, n, flags=0):
            if flags:
                raise BlockingIOError()  # the probe's peek: nothing pending
            row = next(self.rows, None)
            if row is None:
                clock["silent"] = True
                clock["now"] += 0.25
                raise socket.timeout()
            clock["now"] += 0.05
            return row

    class Second(First):
        def recv(self, n, flags=0):
            return b""  # reconnected stream closes at once

    socks = iter([First(), Second()])
    real_tick = collector.Collector.tick

    def tick(self, *a, **k):
        if clock["silent"] and not clock["paused"]:
            clock["paused"] = True
            clock["now"] += 6.0  # the pause outside recv
        return real_tick(self, *a, **k)

    with tempfile.TemporaryDirectory() as td:
        out = Path(td)
        args = collector._selftest_args(
            out, json.loads(rows[0])["run_id"], "split_anchor_6m",
            expected_build="502eea9_09.06", connect_timeout=1,
            tcp_connect_host="socket-double", tcp_connect_port=1)
        with patch.object(collector.socket, "create_connection",
                          side_effect=lambda *a, **k: next(socks)), \
             patch.object(collector.time, "monotonic", side_effect=lambda: clock["now"]), \
             patch.object(collector.Collector, "tick", tick):
            rc = collector.run_tcp_pull(args)
        assert rc != 0 and not (out / "PASS.json").exists()
        report = json.loads((out / "FAIL.json").read_text())
        probe = report["telemetry_link_lost"]["probe"]
        assert clock["paused"], "the pause never ran"
        assert probe["bytes_available"] == 0 and probe["error"] is None, probe
        assert 6.0 <= probe["worst_loop_gap_since_rx_s"] < 7.0, probe
        assert 6.0 <= probe["worst_loop_gap_s"] < 7.0, probe
        assert probe["since_last_byte_s"] >= 6.0, probe
    print(f"PASS pause outside recv -> probe worst gap "
          f"{probe['worst_loop_gap_since_rx_s']}s (since rx), {probe['worst_loop_gap_s']}s (run)")


def stall_run(collector, sleep_s, interrupt=False, threshold_s=None):
    """LINK-PROBE r3/r4 doubles: recorded tape rows, then a silent socket; the
    first silent tick may sleep (a loop blocked outside recv). With interrupt,
    a KeyboardInterrupt is raised right after the watchdog clock starts.
    The collector's monotonic clock is fake; the watchdog's perf_counter is
    real. Returns a dict: rc, report, stack files, stall rows, stack texts,
    and out-dir snapshots at return and after a post-run wait."""
    from unittest.mock import patch
    rows = FIXTURE.read_bytes().splitlines(keepends=True)[:21]
    clock = {"now": 100.0, "silent": False, "slept": False}

    class Sock:
        def __init__(self, rows, silent_ok):
            self.rows = iter(rows)
            self.silent_ok = silent_ok

        def __enter__(self):
            return self

        def __exit__(self, *a):
            pass

        def settimeout(self, t):
            pass

        def gettimeout(self):
            return 0.25

        def setblocking(self, flag):
            pass

        def close(self):
            pass

        def recv(self, n, flags=0):
            if flags:
                raise BlockingIOError()
            row = next(self.rows, None)
            if row is None:
                if not self.silent_ok:
                    return b""
                clock["silent"] = True
                clock["now"] += 0.25
                raise socket.timeout()
            clock["now"] += 0.05
            return row

    socks = iter([Sock(rows, True), Sock([], False)])
    real_tick = collector.Collector.tick
    real_returned = collector.LoopStallWatch.returned

    def collector_loop_stall_tick(self, *a, **k):
        if sleep_s and clock["silent"] and not clock["slept"]:
            clock["slept"] = True
            time.sleep(sleep_s)  # the loop blocked outside recv
        return real_tick(self, *a, **k)

    def returned_then_interrupt(self):
        real_returned(self)
        if clock["silent"]:
            raise KeyboardInterrupt  # right after the clock started

    with tempfile.TemporaryDirectory() as td:
        out = Path(td)
        args = collector._selftest_args(
            out, json.loads(rows[0])["run_id"], "split_anchor_6m",
            expected_build="502eea9_09.06", connect_timeout=1,
            tcp_connect_host="socket-double", tcp_connect_port=1)
        threshold = collector.LOOP_STALL_THRESHOLD_S if threshold_s is None else threshold_s
        with patch.object(collector.socket, "create_connection",
                          side_effect=lambda *a, **k: next(socks)), \
             patch.object(collector.time, "monotonic", side_effect=lambda: clock["now"]), \
             patch.object(collector.Collector, "tick", collector_loop_stall_tick), \
             patch.object(collector, "LOOP_STALL_THRESHOLD_S", threshold), \
             patch.object(collector.LoopStallWatch, "returned",
                          returned_then_interrupt if interrupt else real_returned):
            rc = None
            try:
                rc = collector.run_tcp_pull(args)
            except KeyboardInterrupt:
                if not interrupt:
                    raise
                rc = "interrupted"
        alive = [t.name for t in threading.enumerate()
                 if t.name == "collector-loop-stall-watch"]

        def snapshot():
            ndjson = out / "loop-stalls.ndjson"
            return (sorted(p.name for p in out.iterdir()),
                    ndjson.read_text() if ndjson.exists() else "")

        at_return = snapshot()
        time.sleep(threshold + 0.5)  # a leaked watchdog would fire here
        after_wait = snapshot()
        report = (json.loads((out / "FAIL.json").read_text())
                  if (out / "FAIL.json").exists() else None)
        stacks = sorted(p.name for p in out.glob("loop-stall-*.txt"))
        texts = {name: (out / name).read_text() for name in stacks}
        stall_rows = [json.loads(r) for r in after_wait[1].splitlines()]
        assert alive == [], f"watchdog thread outlived the run: {alive}"
        return {"rc": rc, "report": report, "stacks": stacks, "rows": stall_rows,
                "texts": texts, "at_return": at_return, "after_wait": after_wait}


# The forced stall's own source line, as traceback.format_stack prints it.
FORCED_STALL_MARK = "the loop blocked outside recv"


def forced_stalls(r):
    """Rows whose stack shows the test's forced sleep. Under machine load
    (ctest -j6) the collector loop can also stall genuinely past the
    threshold; those rows are real diagnostics and are allowed, but they
    never carry the forced-sleep frame. Every row (forced or extra) must
    first pass genuine_stall_rows: a row below its own threshold is never
    tolerated."""
    genuine_stall_rows(r)
    return [row for row in r["rows"] if row.get("stack_file")
            and FORCED_STALL_MARK in r["texts"].get(row["stack_file"], "")]


# A stall this far past the threshold has outlived several 0.1 s watchdog
# polls, so its stack must have been captured. A stall that ended just past
# the threshold may legitimately finish before the watchdog's next poll.
STACK_REQUIRED_MARGIN_S = 0.5


def genuine_stall_rows(r):
    """Sol R73: only GENUINE stalls are tolerated. Every row must be at or
    above its own recorded threshold_s, and a row well past it must name a
    stack file that exists in the run directory."""
    for row in r["rows"]:
        assert row.get("event") == "collector_loop_stall", row
        assert type(row.get("threshold_s")) in (int, float) and row["threshold_s"] > 0, row
        assert row["stall_s"] >= row["threshold_s"], f"stall row below its threshold: {row}"
        if row["stall_s"] >= row["threshold_s"] + STACK_REQUIRED_MARGIN_S:
            assert row.get("stack_file") in r["texts"], f"long stall without a stack: {row}"
        if row.get("stack_file") is not None:
            assert row["stack_file"] in r["texts"], f"row names a missing stack file: {row}"


def loop_stall_case(collector):
    """LINK-PROBE r3: a collector loop that stays outside recv for 3 s (real
    sleep in a tick) writes a loop-stall-<n>.txt with the other threads'
    stacks and a loop-stalls.ndjson row; the verdict equals the same run
    without the sleep. Extra genuine stalls under load are tolerated."""
    r0 = stall_run(collector, 0)
    r1 = stall_run(collector, 3.0)
    assert forced_stalls(r0) == [], r0["rows"]
    forced = forced_stalls(r1)
    assert len(forced) == 1, (r1["rows"], r1["stacks"])
    row = forced[0]
    assert 2.9 <= row["stall_s"] < 4.5, row
    assert 0.0 <= row["watchdog_late_s"] < 0.5, row  # sleep releases the GIL
    text1 = r1["texts"][row["stack_file"]]
    assert "collector_loop_stall_tick" in text1 and "run_tcp_pull" in text1, text1[:400]
    # Outcome unchanged by the stall and its watchdog.
    rep0, rep1 = r0["report"], r1["report"]
    assert r0["rc"] == r1["rc"] and rep0["status"] == rep1["status"], (rep0["status"], rep1["status"])
    assert rep0["failure_class"] == rep1["failure_class"], (rep0["failure_class"], rep1["failure_class"])
    assert rep0["heartbeats"] == rep1["heartbeats"]
    print(f"PASS 3 s loop stall -> {row['stack_file']} + row stall_s={row['stall_s']} "
          f"({len(r1['rows']) - 1} extra genuine stall rows); "
          f"verdict unchanged ({rep1['status']} {rep1['failure_class']})")


def loop_stall_interrupt_case(collector):
    """LINK-PROBE r4 (Sol R63 #1): a KeyboardInterrupt right after the watchdog
    clock starts still stops and joins the watchdog; nothing fires after
    cleanup (no new stack file, no new row, no thread). Genuine stalls
    recorded before the interrupt (machine load) are allowed."""
    import faulthandler
    from unittest.mock import patch
    real_arm = faulthandler.dump_traceback_later
    real_cancel = faulthandler.cancel_dump_traceback_later
    counts = {"arm": 0, "cancel": 0}

    def arm(*a, **k):  # Sol's window: a timer armed, then interrupted
        real_arm(*a, **k)
        counts["arm"] += 1
        raise KeyboardInterrupt

    def cancel():
        counts["cancel"] += 1
        real_cancel()

    with patch.object(faulthandler, "dump_traceback_later", arm), \
         patch.object(faulthandler, "cancel_dump_traceback_later", cancel):
        r = stall_run(collector, 0, interrupt=True, threshold_s=0.3)
    real_cancel()
    assert counts["arm"] <= counts["cancel"], f"a faulthandler timer outlived cleanup: {counts}"
    assert r["rc"] == "interrupted", r["rc"]
    assert r["after_wait"] == r["at_return"], (r["at_return"], r["after_wait"])
    assert forced_stalls(r) == [], r["rows"]
    print("PASS interrupt right after arming -> watchdog joined, nothing fired after cleanup")


def loop_stall_start_interrupt_case(collector):
    """LINK-PROBE r5 (Sol R63b): Ctrl-C after Thread.start() succeeds but
    before the collector's setup returns must still stop and join the
    watchdog (cleanup is registered before the thread starts)."""
    from unittest.mock import patch
    real_start = threading.Thread.start

    def start_then_interrupt(self, *a, **k):
        real_start(self, *a, **k)
        if self.name == "collector-loop-stall-watch":
            raise KeyboardInterrupt  # the thread is running; setup not done

    with patch.object(threading.Thread, "start", start_then_interrupt):
        r = stall_run(collector, 0, interrupt=True, threshold_s=0.3)
    # stall_run asserts no collector-loop-stall-watch thread is alive.
    assert r["rc"] == "interrupted", r["rc"]
    # Interrupted before the loop's first recv: no stall can exist at all.
    assert r["stacks"] == [] and r["rows"] == [], (r["stacks"], r["rows"])
    assert r["after_wait"] == r["at_return"], (r["at_return"], r["after_wait"])
    print("PASS interrupt right after the watchdog thread started -> stopped and joined")


def loop_stall_foreign_timer_case(collector):
    """LINK-PROBE r4 (Sol R63 #2): another user's faulthandler timer armed
    before the run still fires during it (the watchdog never replaces or
    cancels the process-wide faulthandler timer), and the forced 1.5 s stall
    is still recorded. Extra genuine stalls under load are tolerated."""
    import faulthandler
    with tempfile.TemporaryFile("w+b") as f:
        faulthandler.dump_traceback_later(1.0, repeat=False, file=f, exit=False)
        try:
            r = stall_run(collector, 1.5, threshold_s=0.3)
        finally:
            faulthandler.cancel_dump_traceback_later()
        f.seek(0)
        dumped = f.read()
    assert b"Thread" in dumped or b"File" in dumped, dumped[:200]
    forced = forced_stalls(r)
    assert len(forced) == 1, (r["rows"], r["stacks"])
    assert 1.4 <= forced[0]["stall_s"] < 3.0, forced
    print(f"PASS foreign faulthandler timer survived ({len(dumped)} B dumped); "
          f"forced stall row stall_s={forced[0]['stall_s']} "
          f"({len(r['rows']) - 1} extra genuine stall rows)")


def travel_freeze_cases(collector):
    """Device-clock fixture tapes distinguish frozen main from a lost stream."""
    for name, expected in (("main_freeze", "main_loop_freeze"),
                           ("healthy_main", "telemetry_link_lost")):
        tape = ROOT / f"tests/fixtures/telemetry/travel_{name}.ndjson"
        rows = [json.loads(line) for line in tape.read_text().splitlines()]
        # Equal to the limit is still the existing stale verdict. Missing,
        # reset and bool clocks must never manufacture a device freeze.
        variants = [(rows[1], expected)]
        if name == "main_freeze":
            for up in (rows[0]["up_ms"] + 5000, None, 1, True):
                variants.append((dict(rows[1], up_ms=up), "telemetry_link_lost"))
            for wf in (None, True, float("nan"), 60):
                variants.append((dict(rows[1], wf=wf), "telemetry_link_lost"))
        for resumed, verdict in variants:
            with tempfile.TemporaryDirectory() as td:
                out = Path(td)
                c = collector.Collector(collector._selftest_args(
                    out, rows[0]["run_id"], "heartbeat_selftest"))
                c.process(rows[0])
                c.link_lost = dict(stall_s=5.1, last_tick=rows[0]["tick"],
                                   last_up_ms=rows[0]["up_ms"], hb_count=c.hb_count,
                                   dropped_partial_bytes=0, reconnected=True)
                c.link_recovering = True
                c.process(resumed)
                c.note_link_resumed()
                assert c.write_result() != 0
                report = json.loads((out / "FAIL.json").read_text())
                assert report["failure_class"] == verdict, report
                assert not (out / "PASS.json").exists()
                if verdict == "main_loop_freeze":
                    assert report["telemetry_link_lost"]["device_gap_ms"] == 5464
                    assert "5464 ms" in report["reason"]
                assert c.args.stale_timeout == 5
    print("PASS travel freeze tapes: device gap / healthy main / clock and wf guards")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--collector", type=Path, default=ROOT / "tools/wii_telemetry_server.py")
    a = ap.parse_args()
    collector = load_collector(a.collector)
    travel_freeze_cases(collector)
    probe_cases(collector)
    paused_tick_case(collector)
    loop_stall_case(collector)
    loop_stall_interrupt_case(collector)
    loop_stall_start_interrupt_case(collector)
    loop_stall_foreign_timer_case(collector)
    report, lost, elapsed = run_case(collector, resumed=True)
    print(f"PASS stall {STALL_S:.0f}s + one reconnect resumed at tick "
          f"{lost['resumed_tick']} -> FAIL {report['failure_class']} "
          f"(stall_s={lost['stall_s']}, elapsed={elapsed:.1f}s)")
    report, lost, elapsed = run_case(collector, resumed=True, freeze=True)
    print(f"PASS reconnect + device gap {lost['device_gap_ms']} ms -> FAIL main_loop_freeze")
    # No resumption: the bounded window closes and the stale class stands.
    collector.LINK_RECONNECT_WINDOW_S = 2.0
    report, lost, elapsed = run_case(collector, resumed=False)
    print(f"PASS reconnect without resumed heartbeats -> FAIL "
          f"{report['failure_class']} (window 2s, elapsed={elapsed:.1f}s)")


if __name__ == "__main__":
    main()
