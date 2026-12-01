"""COLLECTOR-WRITE-STALL: real TCP receive must survive slow disk writes."""
import importlib.util
import json
from pathlib import Path
import socket
import sys
import tempfile
import threading
import time
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))


def load(path=ROOT / "tools/wii_telemetry_server.py"):
    spec = importlib.util.spec_from_file_location("writer_collector", path)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


def slow_socket_case(mod):
    """Every write sleeps 3s; observe consumption BEFORE allowing final flush."""
    with tempfile.TemporaryDirectory() as td:
        out = Path(td)
        listener = socket.socket()
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        rows = [{"event": "writer_probe", "run_id": "writer", "n": n}
                for n in range(1000)]
        for tick, n in enumerate((0, 500, 999)):
            rows[n].update(event="heartbeat", profile="far_idle_2m", tick=tick,
                           fps=60, world_loaded=True, far_view_distance=6)
        payload = [json.dumps(row).encode() + b"\n" for row in rows]
        consumed = []
        write_threads = []
        failures = []
        finished_sending = threading.Event()
        consumed_before_flush = threading.Event()
        original_open = Path.open
        original_process = mod.Collector.process

        class SlowFile:
            def __init__(self, f):
                self.f = f

            def write(self, data):
                write_threads.append(threading.current_thread().name)
                time.sleep(3)
                return self.f.write(data)

            def __getattr__(self, name):
                return getattr(self.f, name)

            def __enter__(self):
                return self

            def __exit__(self, *exc):
                self.f.close()

        def slow_open(path, mode="r", *args, **kwargs):
            f = original_open(path, mode, *args, **kwargs)
            if (path.parent == out and path.name in (
                    "telemetry.ndjson", "telemetry-wire.bin", "latest.json", "latest.json.tmp")
                    and any(c in mode for c in "wax")):
                return SlowFile(f)
            return f

        def process(c, event):
            original_process(c, event)
            consumed.append(event["n"])
            if len(consumed) == len(rows):
                consumed_before_flush.set()

        def sender():
            try:
                with listener.accept()[0] as conn:
                    start = time.perf_counter()
                    for n, data in enumerate(payload):
                        delay = start + n / 1000 - time.perf_counter()
                        if delay > 0:
                            time.sleep(delay)
                        conn.sendall(data)
                    finished_sending.set()
                    # Do not close the socket until the receiver consumed all
                    # rows. A kernel send buffer alone is not consumption proof.
                    consumed_before_flush.wait(8)
            except BaseException as exc:
                failures.append(exc)
            finally:
                listener.close()

        def collect():
            try:
                mod.run_tcp_pull(mod._selftest_args(
                    out, "writer", "far_idle_2m", connect_timeout=2,
                    tcp_connect_host="127.0.0.1",
                    tcp_connect_port=listener.getsockname()[1]))
            except BaseException as exc:
                failures.append(exc)

        tx = threading.Thread(target=sender, name="fake-wii", daemon=True)
        rx = threading.Thread(target=collect, name="receive-test", daemon=True)
        with patch.object(Path, "open", slow_open), patch.object(mod.Collector, "process", process):
            tx.start()
            rx.start()
            try:
                assert finished_sending.wait(4), failures
                assert consumed_before_flush.wait(1), (
                    "disk write blocked socket consumption", len(consumed), write_threads)
            finally:
                # On the old collector, stop after its first 3-second write;
                # do not wait 1000 * 3 seconds merely to demonstrate RED.
                if not consumed_before_flush.is_set():
                    mod.Collector.process = lambda c, e: setattr(c, "done", True)
                tx.join(12)
                rx.join(90)
        assert not tx.is_alive() and not rx.is_alive(), "collector did not flush/exit"
        assert not failures, failures
        assert consumed == list(range(1000))
        assert write_threads and set(write_threads) == {"collector-writer"}, write_threads
        assert (out / "telemetry-wire.bin").read_bytes() == b"".join(payload)
        assert [json.loads(s) for s in (out / "telemetry.ndjson").read_text().splitlines()] == rows
        assert json.loads((out / "latest.json").read_text()) == rows[-1]
        report = json.loads((out / "FAIL.json").read_text())
        # This one-second stream is shorter than the gameplay proof window.
        # Socket EOF must be the only failure; all three heartbeats arrived.
        assert report["failure_class"] == "socket_closed_after_heartbeat", report
        assert report["heartbeats"] == 3, report
        assert "telemetry_link_lost" not in report


def overflow_case(mod):
    with tempfile.TemporaryDirectory() as td:
        c = mod.Collector(mod._selftest_args(Path(td), "overflow", "far_idle_2m"))
        entered = threading.Event()
        release = threading.Event()
        original_open = Path.open

        def blocked_open(path, *args, **kwargs):
            if path.name == "telemetry.ndjson":
                entered.set()
                assert release.wait(10)
            return original_open(path, *args, **kwargs)

        with patch.object(mod, "COLLECTOR_WRITE_QUEUE_SIZE", 4), patch.object(Path, "open", blocked_open):
            with c.collect_writes():
                c.write_event({"event": "probe", "n": 0})
                assert entered.wait(5)
                for n in range(1, 21):
                    c.write_event({"event": "probe", "n": n})
                # Each row submits journal + latest. Queue holds four;
                # the initial row's latest may also still be waiting.
                lost = c.writer.overflow
                assert lost >= 36
                assert not c.done, "overflow must not stop socket consumption"
                release.set()
                c.pass_reason = "synthetic gameplay success"
                assert c.write_result() == 1
                assert c.writer.closed and not c.writer.thread.is_alive()
        report = json.loads((c.out / "FAIL.json").read_text())
        diagnostic = json.loads((c.out / "collector-writer.json").read_text())
        assert report["failure_class"] == "collector_write_overflow", report
        assert f"overflow={lost}" in report["reason"]
        assert diagnostic == {"overflow": lost, "errors": 0, "first_error": None}
        assert not (c.out / "PASS.json").exists()


def flush_cases(mod):
    """The verdict can see bytes only after close, including buffered close errors."""
    for exit_kind in ("verdict", "exception", "write_error", "close_error"):
        with tempfile.TemporaryDirectory() as td:
            c = mod.Collector(mod._selftest_args(Path(td), "flush", "far_idle_2m"))
            original_open = Path.open
            closed = []
            row = {"event": "probe", "text": "\u03c0\r\nlast"}

            class File:
                def __init__(self, f):
                    self.f = f

                def write(self, data):
                    if exit_kind == "write_error":
                        raise OSError("injected disk write refusal")
                    return self.f.write(data)

                def close(self):
                    self.f.close()
                    closed.append(True)
                    if exit_kind == "close_error":
                        raise OSError("injected buffered close refusal")

                def __getattr__(self, name):
                    return getattr(self.f, name)

            def opened(path, mode="r", *args, **kwargs):
                if path.name in ("PASS.json", "FAIL.json") and mode == "w":
                    assert closed and not c.writer.thread.is_alive(), "verdict overtook journal close"
                    if exit_kind not in ("write_error", "close_error"):
                        assert json.loads(c.telemetry_path.read_text()) == row
                        assert json.loads(c.latest_path.read_text()) == row
                f = original_open(path, mode, *args, **kwargs)
                return File(f) if path.name == "telemetry.ndjson" and mode == "a" else f

            class ExpectedExit(Exception):
                pass

            with patch.object(Path, "open", opened):
                try:
                    with c.collect_writes():
                        c.write_event(row)
                        c.journal("vehicle-wire.ndjson", '{"raw": 1}\n', newline="")
                        c.write_wire("telemetry-wire.bin", b"partial\x00tail")
                        if exit_kind == "exception":
                            raise ExpectedExit()
                        c.pass_reason = "synthetic gameplay success"
                        assert c.write_result() == (1 if exit_kind.endswith("error") else 0)
                except ExpectedExit:
                    assert exit_kind == "exception"
            assert closed and not c.writer.thread.is_alive()
            assert (c.out / "vehicle-wire.ndjson").read_bytes() == b'{"raw": 1}\n'
            assert (c.out / "telemetry-wire.bin").read_bytes() == b"partial\x00tail"
            if exit_kind.endswith("error"):
                report = json.loads((c.out / "FAIL.json").read_text())
                assert report["failure_class"] == "collector_write_failed", report
                assert "OSError: injected" in report["reason"]
                assert not (c.out / "PASS.json").exists()
            else:
                assert json.loads(c.telemetry_path.read_text()) == row
                assert json.loads(c.latest_path.read_text()) == row


def buffered_snapshot_case(mod):
    with tempfile.TemporaryDirectory() as td:
        c = mod.Collector(mod._selftest_args(Path(td), "snapshots", "far_idle_2m"))
        opens = []
        replacements = []
        original_open = Path.open
        original_replace = mod.os.replace

        def opened(path, mode="r", *args, **kwargs):
            if any(ch in mode for ch in "wax"):
                opens.append((path.name, mode))
            return original_open(path, mode, *args, **kwargs)

        def replaced(src, dst):
            replacements.append((Path(src).name, Path(dst).name))
            original_replace(src, dst)

        # A frozen writer clock proves that per-row latest updates cannot
        # bypass the one-second throttle, regardless of worker scheduling.
        with patch.object(mod.time, "perf_counter", return_value=100), \
                patch.object(Path, "open", opened), patch.object(mod.os, "replace", replaced):
            with c.collect_writes():
                row = {"event": "snapshot"}
                for n in range(200):
                    row["n"] = n
                    c.write_event(row)
                    c.write_wire("telemetry-wire.bin", bytes([n]))
                row["n"] = -1  # queued rows must be immutable snapshots
                for _ in range(20000):
                    c.write_wire("telemetry-wire.bin", b"x")
            assert c.writer.overflow == 0, "tiny wire fragments exhausted the queue"
        assert opens.count(("telemetry.ndjson", "a")) == 1, opens
        assert opens.count(("telemetry-wire.bin", "wb")) == 1, opens
        assert opens.count(("latest.json.tmp", "w")) == 1, opens
        assert replacements == [("latest.json.tmp", "latest.json")], replacements
        assert not (c.out / "latest.json.tmp").exists()
        assert (c.out / "telemetry-wire.bin").read_bytes() == bytes(range(200)) + b"x" * 20000
        assert [json.loads(s)["n"] for s in c.telemetry_path.read_text().splitlines()] == list(range(200))
        assert json.loads(c.latest_path.read_text())["n"] == 199


def replay_writer_failure_case(mod):
    import contextlib
    import io
    with tempfile.TemporaryDirectory() as td:
        src = Path(td)
        rows = [dict(event="heartbeat", run_id="writer-replay", profile="far_walk_6m",
                     build_id="abc_06.27",
                     world_loaded=True, far_view_distance=6, fring=1,
                     x=n * 0.5, y=70, z=8, fps=60) for n in range(300)]
        rows += [dict(event="mem2_census", run_id="writer-replay", profile="far_walk_6m",
                      build_id="abc_06.27", up_ms=300000, mem2_refusals=0),
                 dict(event="profile_done", run_id="writer-replay", profile="far_walk_6m", status="ok")]
        (src / "telemetry.ndjson").write_text("".join(json.dumps(row) + "\n" for row in rows))
        args = mod.parse_collector_args(["--replay", str(src)])
        normal = io.StringIO()
        with contextlib.redirect_stdout(normal):
            assert mod.replay_run_dir(args) == 0, normal.getvalue()[-1500:]

        def reject(writer, *args, **kwargs):
            writer.overflow += 1

        output = io.StringIO()
        with contextlib.redirect_stdout(output), patch.object(mod.CollectorWriter, "submit", reject):
            assert mod.replay_run_dir(args) == 1
        assert "collector_write_overflow" in output.getvalue(), output.getvalue()[-1500:]
        assert "overflow=904" in output.getvalue(), output.getvalue()[-1500:]


def redirected_log_case(mod):
    with tempfile.TemporaryDirectory() as td:
        c = mod.Collector(mod._selftest_args(Path(td), "log", "far_idle_2m"))
        entered = threading.Event()
        release = threading.Event()
        threads = []
        chunks = []

        class Output:
            def write(self, data):
                threads.append(threading.current_thread().name)
                chunks.append(data)
                entered.set()
                assert release.wait(5)
                return len(data)

            def flush(self):
                threads.append(threading.current_thread().name)

        with patch.object(sys, "stdout", Output()):
            with c.collect_writes():
                c.log("first", 1, sep=":", end="!", flush=True)
                try:
                    assert entered.wait(5)
                    # Even while redirected stdout is blocked, both callers
                    # return and can continue receiving/processing rows.
                    c.log("second", flush=True)
                    c.write_event({"event": "probe"})
                finally:
                    release.set()
        assert threads and set(threads) == {"collector-writer"}, threads
        assert "".join(chunks) == "first:1!second\n", chunks


def capture_replays(mod, target):
    """Exercise --replay, retaining its normally temporary outputs for comparison.

    Ordinary replay does not materialize a verdict; force that at temporary
    directory exit for BOTH versions, without changing ingestion or grading.
    """
    import shutil
    import contextlib
    import io
    target.mkdir(parents=True, exist_ok=True)
    original_init = mod.Collector.__init__
    temporary_directory = tempfile.TemporaryDirectory
    active = []

    def init(c, args):
        original_init(c, args)
        active[:] = [c]

    class Capture(temporary_directory):
        def __exit__(self, *args):
            c = active[0]
            c.write_result()
            shutil.copytree(c.out, target / name)
            return super().__exit__(*args)

    with patch.object(mod.Collector, "__init__", init), patch.object(mod.tempfile, "TemporaryDirectory", Capture):
        for name in ("b44_ps1", "b44_mpp3", "b44_cart2", "b44_po1"):
            args = mod.parse_collector_args([
                "--replay", str(ROOT.parent / "wii" / name)])
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                rc = mod.replay_run_dir(args)
            (target / name / "replay-rc.txt").write_text(str(rc))
            (target / name / "replay-stdout.log").write_text(output.getvalue())


def compare_replays(before, after):
    import hashlib
    table = []
    for old_dir in sorted(before.iterdir()):
        new_dir = after / old_dir.name
        names = {p.name for p in old_dir.iterdir()}
        assert names == {p.name for p in new_dir.iterdir()}, old_dir.name
        exact = []
        timing_only = []
        for name in sorted(names):
            old, new = (old_dir / name).read_bytes(), (new_dir / name).read_bytes()
            if old == new:
                exact.append(name)
                continue
            assert name in ("PASS.json", "FAIL.json"), (old_dir.name, name)
            a, b = json.loads(old), json.loads(new)
            for obj in (a, b):
                obj.pop("elapsed_seconds", None)
                obj.get("failure_context", {}).pop("seconds_since_last_heartbeat", None)
            assert a == b, (old_dir.name, name, a, b)
            timing_only.append(name)
        verdict_name = "PASS.json" if "PASS.json" in names else "FAIL.json"
        verdict = json.loads((new_dir / verdict_name).read_bytes())
        table.append({"run": old_dir.name, "status": verdict["status"],
                      "reason": verdict["reason"], "byte_identical": exact,
                      "host_timing_only": timing_only,
                      "telemetry_sha256": hashlib.sha256((new_dir / "telemetry.ndjson").read_bytes()).hexdigest()})
    print(json.dumps(table, indent=2))



def share_retry_case(mod):
    for permanent in (False, True):
        with tempfile.TemporaryDirectory() as td:
            c = mod.Collector(mod._selftest_args(Path(td), "share", "far_idle_2m"))
            attempts = []
            original = mod.os.replace
            def replace(src, dst):
                attempts.append(1)
                if permanent or len(attempts) < 3:
                    exc = PermissionError("injected Windows sharing violation")
                    exc.winerror = 32 if len(attempts) % 2 else 5
                    raise exc
                return original(src, dst)
            with patch.object(mod.os, "replace", replace):
                with c.collect_writes():
                    c.write_event({"event": "share"})
                    c.pass_reason = "synthetic success"
                    assert c.write_result() == int(permanent), (permanent, c.fail_reason)
            assert 3 <= len(attempts) <= 10, attempts
            assert (c.out / ("FAIL.json" if permanent else "PASS.json")).exists()


def first_failure_case(mod):
    for overflow in (False, True):
        with tempfile.TemporaryDirectory() as td:
            c = mod.Collector(mod._selftest_args(Path(td), "first", "far_idle_2m"))
            with c.collect_writes():
                c.fail("original heartbeat fault", "vehicle_heartbeat_fault")
                if overflow:
                    c.writer.overflow = 1
                else:
                    c.writer._error(OSError("secondary disk fault"))
                assert c.write_result() == 1
            report = json.loads((c.out / "FAIL.json").read_text())
            assert report["reason"] == "original heartbeat fault", report["reason"]
            assert report["failure_class"] == "vehicle_heartbeat_fault", report["failure_class"]
            diagnostic = json.loads((c.out / "collector-writer.json").read_text())
            assert diagnostic["overflow"] if overflow else diagnostic["errors"]


def synthetic_cart_direction_case(mod):
    import copy
    spec = importlib.util.spec_from_file_location(
        "cart_fixture", ROOT / "tests/test_vehicle_smoke_evidence.py")
    fixture = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(fixture)
    tape = fixture.Tape("cart")
    attempt = tape.positive("cart")
    tape.ride(attempt)
    evidence = mod.VehicleSmokeEvidence("synthetic-cart", "cart")
    evidence.rows = tape.rows
    start = evidence.rows_for("action_result", site="authority", status="applied")[0]
    start["vehicle"]["pos"][2] = 2.5
    rides = evidence.rows_for("ride_sample")
    # Check both summaries independently so a bad client counter cannot hide
    # behind a valid authority summary (or vice versa).
    for z, positive, negative, valid in (
            (2.0, 0, 10, True), (3.0, 10, 0, True),
            (2.0, 0, 0, False), (3.0, 0, 0, False),
            (2.0, 1, 0, False), (3.0, 0, 1, False)):
        for bad_stage in (0, 1):
            rows = copy.deepcopy(rides)
            for row in rows:
                row["vehicle"].update(pos=[0., 64., z],
                                      positive_steps=10 if z > 2.5 else 0,
                                      negative_steps=10 if z < 2.5 else 0)
            rows[bad_stage]["vehicle"].update(positive_steps=positive, negative_steps=negative)
            try:
                evidence.ride(*rows)
            except mod.VehicleSmokeError as exc:
                assert not valid and str(exc) == "vehicle_ride_cart_control", (z, positive, negative, exc)
            else:
                assert valid, ("invalid cart steps passed", z, positive, negative, bad_stage)
    print("PASS synthetic cart direction: matching steps pass; absent/wrong-direction steps fail")


def cart_direction_case(mod):
    import copy
    tape = ROOT.parent / "wii/b45_cart2/telemetry.ndjson"
    if not tape.exists():
        raise AssertionError("required real b45_cart2 tape unavailable: " + str(tape))
    rows = [json.loads(line) for line in tape.read_text().splitlines()]
    evidence = mod.VehicleSmokeEvidence("b45_cart2_s12345", "cart")
    evidence.rows = [r for r in rows if r.get("event", "").startswith("vehicle_smoke.")]
    servers = [r for r in evidence.rows if r.get("stage") == "server" and "eligible_updates" in r
               and r["target"]["kind"] == "cart" and r["eligible_updates"] >= 100]
    assert servers, "real tape lacks cart windows"
    assert any(r["vehicle"]["negative_steps"] > 0 and r["vehicle"]["positive_steps"] == 0
               for r in servers), "real tape lacks negative-only cart travel"
    for server in servers:
        client = next(r for r in evidence.rows if r.get("stage") == "client"
                      and r.get("window_id") == server["window_id"] and "eligible_updates" in r)
        evidence.ride(server, client)
        start = [r for r in evidence.rows_for("action_result", site="authority", status="applied")
                 if r["target"] == server["target"] and r["request_seq"] == server["request_seq"]
                 and r["action"] in ("mount", "switch") and r["seq"] < server["seq"]][-1]
        bad_s, bad_c = copy.deepcopy(server), copy.deepcopy(client)
        for r in (bad_s, bad_c):
            for field in ("positive_steps", "negative_steps"):
                r["vehicle"][field] = start["vehicle"][field]
        try:
            evidence.ride(bad_s, bad_c)
        except mod.VehicleSmokeError as exc:
            assert str(exc) == "vehicle_ride_cart_control", exc
        else:
            raise AssertionError("no-step tape passed cart control gate")
    # Replay the unfiltered real run through the normal parser and grader too.
    # It remains incomplete (missing run_ok); only this control gate is proven.
    import contextlib
    import io
    import shutil
    passed = []
    original_ride = mod.VehicleSmokeEvidence.ride
    def ride(evidence, server, client, minimum=100):
        result = original_ride(evidence, server, client, minimum)
        if server["target"]["kind"] == "cart" and minimum == 100:
            passed.append(server["window_id"])
        return result
    output = io.StringIO()
    with contextlib.redirect_stdout(output), patch.object(mod.VehicleSmokeEvidence, "ride", ride):
        assert mod.replay_run_dir(mod.parse_collector_args(["--replay", str(tape.parent)])) == 1
    assert len(passed) >= len(servers), passed
    assert "vehicle_ride_cart_control" not in output.getvalue(), output.getvalue()[-500:]
    with tempfile.TemporaryDirectory() as td:
        source = Path(td)
        shutil.copyfile(tape.parent / "FAIL.json", source / "FAIL.json")
        altered = []
        for line in (tape.parent / "vehicle-wire.ndjson").read_text().splitlines():
            row = json.loads(line)
            vehicle = row.get("vehicle", {})
            if isinstance(vehicle, dict) and "positive_steps" in vehicle:
                vehicle["positive_steps"] = vehicle["negative_steps"] = 0
            altered.append(json.dumps(row) + "\n")
        (source / "vehicle-wire.ndjson").write_text("".join(altered))
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            assert mod.replay_run_dir(mod.parse_collector_args(["--replay", str(source)])) == 1
        assert "vehicle_ride_cart_control" in output.getvalue(), output.getvalue()[-500:]
    print("PASS real b45_cart2 replay cart windows:", len(servers), "and no-step replay FAIL")


def shutdown_case(mod):
    # Healthy worker flushes rows AND a partial wire tail before close.
    with tempfile.TemporaryDirectory() as td:
        c = mod.Collector(mod._selftest_args(Path(td), "tail", "far_idle_2m"))
        with c.collect_writes():
            c.write_event({"event": "tail"})
            c.write_wire("telemetry-wire.bin", b"partial")
            deadline = time.monotonic() + 3
            while time.monotonic() < deadline:
                path = c.out / "telemetry-wire.bin"
                if path.exists() and path.read_bytes() == b"partial" and c.telemetry_path.read_bytes():
                    break
                time.sleep(.01)
            else:
                raise AssertionError("row/partial wire tail not flushed before close")
    # A partial tail must not overtake queued full chunks across batch limits.
    with tempfile.TemporaryDirectory() as td:
        c = mod.Collector(mod._selftest_args(Path(td), "order", "far_idle_2m"))
        entered, release = threading.Event(), threading.Event()
        original_open = Path.open
        def opened(path, *args, **kwargs):
            if path.name == "telemetry.ndjson":
                entered.set()
                assert release.wait(5)
            return original_open(path, *args, **kwargs)
        with patch.object(Path, "open", opened):
            with c.collect_writes():
                c.write_event({"event": "park"})
                assert entered.wait(2)
                chunks = [bytes([n % 251]) * 4096 for n in range(1400)]
                for chunk in chunks:
                    c.write_wire("telemetry-wire.bin", chunk)
                c.write_wire("telemetry-wire.bin", b"tail")
                release.set()
        assert (c.out / "telemetry-wire.bin").read_bytes() == b"".join(chunks) + b"tail"
    # Blocked stdout must not hold finalization indefinitely or replace cause.
    with tempfile.TemporaryDirectory() as td:
        c = mod.Collector(mod._selftest_args(Path(td), "timeout", "far_idle_2m"))
        entered, release = threading.Event(), threading.Event()
        class Output:
            def write(self, data):
                entered.set()
                assert release.wait(5)
            def flush(self):
                pass
        try:
            with patch.object(sys, "stdout", Output()), patch.object(mod, "COLLECTOR_WRITE_CLOSE_SECONDS", .05):
                with c.collect_writes():
                    c.log("blocked")
                    assert entered.wait(2)
                    start = time.monotonic()
                    c.pass_reason = "synthetic success"
                    assert c.write_result() == 1
                    assert time.monotonic() - start < 1
                    report = json.loads((c.out / "FAIL.json").read_text())
                    assert report["failure_class"] == "collector_write_failed", report
                    assert "drain timed out" in report["reason"]
        finally:
            release.set()
            c.writer.thread.join(3)
        assert not c.writer.thread.is_alive()
    # Submit racing close is either admitted before drain or synchronously
    # journalled after close; neither RuntimeError nor a post-sentinel loss.
    with tempfile.TemporaryDirectory() as td:
        c = mod.Collector(mod._selftest_args(Path(td), "race", "far_idle_2m"))
        with c.collect_writes():
            writer = c.writer
            original = writer.submit
            entered, release = threading.Event(), threading.Event()
            def delayed(*args, **kwargs):
                entered.set()
                assert release.wait(3)
                return original(*args, **kwargs)
            errors = []
            def watchdog():
                try:
                    c.journal("loop-stalls.ndjson", '{"event":"race"}\n')
                except BaseException as exc:
                    errors.append(exc)
            with patch.object(writer, "submit", delayed):
                t = threading.Thread(target=watchdog)
                t.start()
                assert entered.wait(2)
                writer.close()
                release.set()
                t.join(3)
            assert not t.is_alive() and not errors, errors
            assert json.loads((c.out / "loop-stalls.ndjson").read_text()) == {"event":"race"}
    print("PASS flushed tails before close, bounded stuck-stdout FAIL, watchdog close race")


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "--capture-replays":
        capture_replays(load(Path(sys.argv[2])), Path(sys.argv[3]))
        return
    if len(sys.argv) > 1 and sys.argv[1] == "--compare-replays":
        compare_replays(Path(sys.argv[2]), Path(sys.argv[3]))
        return
    if len(sys.argv) > 1 and sys.argv[1] == "--round2":
        mod = load(Path(sys.argv[3])) if len(sys.argv) > 3 else load()
        globals()[sys.argv[2] + "_case"](mod)
        print("PASS", sys.argv[2])
        return
    mod = load(Path(sys.argv[1])) if len(sys.argv) > 1 else load()
    synthetic_cart_direction_case(mod)
    share_retry_case(mod)
    first_failure_case(mod)
    shutdown_case(mod)
    slow_socket_case(mod)
    print("PASS slow 3-second writes: 1000 rows consumed at 1kHz, ordered flush, no link loss")
    overflow_case(mod)
    print("PASS bounded queue: counted overflow keeps receiving and overrides PASS")
    flush_cases(mod)
    print("PASS flush ordering: verdict, exception exit, write error, buffered close error")
    buffered_snapshot_case(mod)
    print("PASS persistent buffered handles, immutable rows, throttled atomic latest snapshot")
    replay_writer_failure_case(mod)
    print("PASS replay drains writer and refuses PASS after counted overflow")
    redirected_log_case(mod)
    print("PASS redirected log writes/flushes stay on the writer with identical text/order")


if __name__ == "__main__":
    main()
