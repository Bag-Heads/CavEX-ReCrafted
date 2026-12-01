"""Fail-closed offline soak memory judge (ZLIBPOOL thresholds, 2026-11-05).

The collector supplies already identity-accepted heartbeat dictionaries.
CLI replay requires exact run/build/profile identity for heartbeat and heap_probe events.
No device, network, third-party packages, or allocator behavior is involved.
"""
import argparse
import json
import math
from pathlib import Path
from statistics import median

WARMUP_SECONDS = 300
MINUTE_SECONDS = 60
MIN_POSTWARMUP_MINUTES = 5
BASELINE_MINUTES = 3
END_MINUTES = 3
MAX_LEAK_KB_PER_MINUTE = 8.0
MAX_END_DROP_KB = 512.0
MAX_HEARTBEAT_GAP_SECONDS = 5.0
MAX_TERMINAL_SLACK_SECONDS = 2.0
POOLS = ("mem1_free_kb", "mem2_free_kb", "heap_free_kb", "true_free_kb")
MIN_TRUE_FREE_KB = 3072
MIN_LARGEST_BLOCK_KB = 1024
MIN_ARENA1_KB = 1500
MAX_HOLES_GROWTH_KB_PER_MINUTE = 8.0
MAX_PROBE_GAP_SECONDS = 150
MIN_MEM2_CARVE_FREE_KB = 2048
MIN_MEM2_CARVE_LARGEST_BYTES = 1024 * 1024
FRAGMENTATION_FIELDS = ("heap_arena_kb", "uord_kb", "ford_kb", "keep_kb",
                        "arena1_kb", "arena2_lo", "heap_largest_kb", "probe_us",
                        "mem2_refusals")
# Optional attribution only. First four are physical MEM1 requested bytes;
# column headers use the general heap; heap_light_b excludes strict MEM2 storage.
# Wire m1k values are ceil KiB: reconstructed byte counts are upper bounds
# with at most 1023 bytes of rounding, not sub-KiB allocator measurements.
OWNERS = ("m1_chunk_b", "m1_region_b", "m1_publication_b", "m1_entity_index_b",
          "heap_column_b", "heap_light_b")


class LeakJudge:
    def __init__(self, duration_seconds):
        if (isinstance(duration_seconds, bool)
                or not isinstance(duration_seconds, (int, float))
                or not math.isfinite(duration_seconds) or duration_seconds <= 0):
            raise ValueError("duration_seconds must be finite and positive")
        self.duration_seconds = duration_seconds
        self.first_ms = None
        self.last_ms = None
        self.heartbeats = 0
        self.errors = []
        self.gaps = []
        self.minutes = {}
        self.minimum = {pool: None for pool in POOLS}
        self.arena2_initial = None
        self.largest_min = None
        self.fragmentation_samples = 0
        self.probe_times = []
        self.probe_events = 0
        self.mem2_carve_min = None
        self.mem2_largest_min = None
        self.mem2_refusals = 0
        self.census_ms = None
        self.probe_us_max = 0
        self.owners = {key: dict(samples=0, first_bytes=None, last_bytes=None,
                                peak_bytes=None) for key in OWNERS}

    def _error(self, message):
        if message not in self.errors:
            self.errors.append(message)

    def _probe(self, event):
        self.probe_events += 1
        now = event.get("up_ms")
        if type(now) is not int or not 0 <= now < 2**64:
            self._error("missing/invalid heap_probe up_ms (uint64 required)")
            return
        if self.probe_times and now < self.probe_times[-1]:
            self._error("heap_probe timestamp reversal/reset")
            return
        self.probe_times.append(now)
        valid = event.get("valid") is True
        for key in FRAGMENTATION_FIELDS:
            if type(event.get(key)) is not int or not 0 <= event[key] < 2**32:
                self._error(f"fragmentation not measured: missing/invalid {key}")
                valid = False
        if not valid:
            self._error("fragmentation not measured: invalid heap_probe")
            return
        self.fragmentation_samples += 1
        self.probe_us_max = max(self.probe_us_max, event["probe_us"])
        self.mem2_refusals = max(self.mem2_refusals, event["mem2_refusals"])
        if self.mem2_refusals:
            self._error("MEM2 codec/slab/light refusal recorded")
        if self.first_ms is None or now < self.first_ms + WARMUP_SECONDS * 1000:
            return
        if self.arena2_initial is None:
            self.arena2_initial = event["arena2_lo"]
        if event["arena2_lo"] != self.arena2_initial:
            self._error("MEM2 spill: Arena2Lo changed (libogc sbrk grows upward)")
        largest = max(event["arena1_kb"], event["heap_largest_kb"])
        self.largest_min = largest if self.largest_min is None else min(self.largest_min, largest)
        if largest < MIN_LARGEST_BLOCK_KB:
            self._error("largest free block < 1024 KiB")
        if event["arena1_kb"] < MIN_ARENA1_KB:
            self._error("arena1 minimum < 1500 KiB")

    def _census(self, event):
        now, count = event.get("up_ms"), event.get("mem2_refusals")
        if (type(now) is not int or not 0 <= now < 2**64
                or type(count) is not int or not 0 <= count < 2**32
                or count < self.mem2_refusals
                or (self.census_ms is not None and now < self.census_ms)):
            self._error("missing/invalid final MEM2 refusal census")
            return
        self.census_ms = now
        self.mem2_refusals = count
        if count:
            self._error("MEM2 codec/slab/light refusal recorded")

    def note(self, event):
        if event.get("event") == "mem2_census":
            self._census(event)
            return
        if event.get("event") == "heap_probe":
            self._probe(event)
            return
        if event.get("event") != "heartbeat":
            return
        self.heartbeats += 1
        now = event.get("up_ms")
        # hw_telemetry.c heartbeat_uptime_ms emits a uint64, unlike some
        # observer-event clocks. Never disguise a device reset as uint32 wrap.
        if type(now) is not int or not 0 <= now < 2**64:
            self._error("missing/invalid heartbeat up_ms (uint64 required)")
            return
        if self.last_ms is not None:
            if now < self.last_ms:
                self._error("heartbeat timestamp reversal/reset")
                return
            gap = (now - self.last_ms) / 1000
            if gap > MAX_HEARTBEAT_GAP_SECONDS:
                self.gaps.append(dict(start_up_ms=self.last_ms, end_up_ms=now,
                                      gap_seconds=gap))
                self._error("heartbeat gap exceeds 5 seconds: possible hang or missing evidence")
        if self.first_ms is None:
            self.first_ms = now
        self.last_ms = now
        minute = (now - self.first_ms) // (MINUTE_SECONDS * 1000)
        minima = self.minutes.setdefault(minute, {})
        for key in OWNERS:
            packed = event.get("m1k")
            if isinstance(packed, list) and len(packed) == len(OWNERS):
                raw = packed[OWNERS.index(key)]
                value = raw * 1024 if type(raw) is int and 0 <= raw <= 4194304 else None
            else:
                value = event.get(key)
            if type(value) is not int or not 0 <= value <= 2**32:
                continue  # legacy or absent attribution never alters verdict
            owner = self.owners[key]
            if not owner["samples"]:
                owner["first_bytes"] = owner["peak_bytes"] = value
            owner["samples"] += 1
            owner["last_bytes"] = value
            owner["peak_bytes"] = max(owner["peak_bytes"], value)
            minima[key] = max(minima.get(key, value), value)
        event = dict(event)
        if all(type(event.get(k)) is int and event[k] >= 0
               for k in ("mem1_free_kb", "heap_free_kb")):
            event["true_free_kb"] = event["mem1_free_kb"] + event["heap_free_kb"]
        else:
            event.pop("true_free_kb", None)  # never trust a supplied derived field
        postwarm = now >= self.first_ms + WARMUP_SECONDS * 1000
        for key, floor in (("mem2_carve_free_kb", MIN_MEM2_CARVE_FREE_KB),
                           ("mem2_carve_largest_allocatable_bytes", MIN_MEM2_CARVE_LARGEST_BYTES)):
            value = event.get(key)
            if type(value) is not int or not 0 <= value < 2**32:
                self._error(f"missing/invalid {key}")
                continue
            if not postwarm:
                continue
            if key == "mem2_carve_free_kb":
                self.mem2_carve_min = value if self.mem2_carve_min is None else min(self.mem2_carve_min, value)
            else:
                self.mem2_largest_min = value if self.mem2_largest_min is None else min(self.mem2_largest_min, value)
                if event.get("mem2_carve_largest_valid") is not True:
                    self._error("MEM2 carve largest allocatable not measured")
            if value < floor:
                self._error(f"{key} minimum < {floor}")
        if postwarm and type(event.get("mem1_free_kb")) is int and event["mem1_free_kb"] < MIN_ARENA1_KB:
            self._error("arena1 minimum < 1500 KiB")
        if postwarm and type(event.get("true_free_kb")) is int and event["true_free_kb"] < MIN_TRUE_FREE_KB:
            self._error("true_free minimum < 3072 KiB")
        for pool in POOLS:
            value = event.get(pool)
            if type(value) is not int or value < 0:
                self._error(f"missing/invalid {pool} (nonnegative integer KiB required)")
                continue
            if postwarm and (self.minimum[pool] is None or value < self.minimum[pool]):
                self.minimum[pool] = value
            minima[pool] = min(minima.get(pool, value), value)

    def report(self):
        errors = list(self.errors)
        if self.census_ms is None or self.last_ms is None or self.census_ms < self.last_ms:
            errors.append("final MEM2 refusal census missing/stale: tail unmeasured")
        measured = bool(self.probe_events) and self.fragmentation_samples == self.probe_events
        if not measured:
            errors.append("fragmentation not measured: heap_probe missing/invalid")
        if self.first_ms is not None and self.last_ms is not None:
            # Include leading/trailing coverage, not only adjacent events: a
            # missing last probe must not pass just because earlier pairs fit.
            stamps = [self.first_ms] + [t for t in self.probe_times
                      if self.first_ms <= t <= self.last_ms] + [self.last_ms]
            warmup_end = self.first_ms + WARMUP_SECONDS * 1000
            for a, b in zip(stamps, stamps[1:]):
                if b > warmup_end and b - a > MAX_PROBE_GAP_SECONDS * 1000:
                    errors.append("heap_probe gap exceeds 150 seconds after warmup")
                    measured = False
                    break
        span = 0 if self.first_ms is None else (self.last_ms - self.first_ms) / 1000
        if not self.heartbeats:
            errors.append("no heartbeat data")
        if span < self.duration_seconds - MAX_TERMINAL_SLACK_SECONDS:
            errors.append(f"insufficient duration evidence: {span:g}s < requested {self.duration_seconds:g}s minus 2s")
        # A bin is complete only once its end was actually witnessed. Exclude
        # a terminal partial bin from both slope and end-level estimates.
        complete = int(span // MINUTE_SECONDS)
        warmup_minute = WARMUP_SECONDS // MINUTE_SECONDS
        post_indices = range(warmup_minute, complete)
        if complete - warmup_minute < MIN_POSTWARMUP_MINUTES:
            errors.append("fewer than 5 complete post-warm-up minutes")
        pools = {}
        for pool in POOLS:
            baseline_indices = (range(warmup_minute, warmup_minute + BASELINE_MINUTES)
                                if pool == "true_free_kb" else
                                range(warmup_minute - BASELINE_MINUTES, warmup_minute))
            baseline = [self.minutes[i][pool] for i in baseline_indices
                        if pool in self.minutes.get(i, {})]
            post = [(i, self.minutes[i][pool]) for i in post_indices
                    if pool in self.minutes.get(i, {})]
            if len(baseline) != BASELINE_MINUTES or len(post) != len(post_indices):
                errors.append(f"{pool}: missing complete minute evidence")
            slope = drop = None
            if len(post) >= MIN_POSTWARMUP_MINUTES and len(baseline) == BASELINE_MINUTES:
                # Theil-Sen on per-minute low-water marks resists a small
                # number of unusual minutes without hiding steady depletion.
                slope = median((b[1] - a[1]) / (b[0] - a[0])
                               for index, a in enumerate(post) for b in post[index + 1:])
                drop = median(baseline) - median(value for _, value in post[-END_MINUTES:])
                if pool in ("true_free_kb", "mem2_free_kb") and slope < -MAX_LEAK_KB_PER_MINUTE:
                    errors.append(f"{pool}: leak slope {slope:g} KiB/min < -{MAX_LEAK_KB_PER_MINUTE:g}")
                if pool in ("true_free_kb", "mem2_free_kb") and drop > MAX_END_DROP_KB:
                    errors.append(f"{pool}: end drop {drop:g} KiB > {MAX_END_DROP_KB:g}")
                if pool == "heap_free_kb" and slope > MAX_HOLES_GROWTH_KB_PER_MINUTE:
                    errors.append(f"fordblks: fragmentation slope {slope:g} KiB/min > +8")
            pools[pool] = dict(min_free_kb=self.minimum[pool],
                               slope_kb_per_minute=slope, end_drop_kb=drop,
                               postwarmup_minutes=len(post))
        owners = {}
        for key in OWNERS:
            post = [(i, self.minutes[i][key]) for i in post_indices
                    if key in self.minutes.get(i, {})]
            slope = None
            if len(post) >= MIN_POSTWARMUP_MINUTES:
                slope = median((b[1] - a[1]) / ((b[0] - a[0]) * 1024)
                               for index, a in enumerate(post) for b in post[index + 1:])
            owners[key] = dict(self.owners[key], slope_kb_per_minute=slope)
        return dict(status="FAIL" if errors else "PASS", errors=errors, pools=pools,
                    allocation_owners=owners,
                    fragmentation=dict(measured=measured,
                                       status="PASS" if measured and not errors else "FAIL",
                                       samples=self.fragmentation_samples,
                                       largest_block_min_kb=self.largest_min,
                                       arena2_initial=self.arena2_initial,
                                       max_probe_us=self.probe_us_max),
                    mem2_carve=dict(min_free_kb=self.mem2_carve_min,
                                    min_largest_allocatable_bytes=self.mem2_largest_min,
                                    refusals=self.mem2_refusals,
                                    final_census_up_ms=self.census_ms),
                    gaps=list(self.gaps), heartbeats=self.heartbeats,
                    first_up_ms=self.first_ms, last_up_ms=self.last_ms,
                    observed_seconds=span, requested_seconds=self.duration_seconds,
                    policy=dict(warmup_seconds=WARMUP_SECONDS,
                                estimator="Theil-Sen over complete per-minute minima",
                                max_leak_kb_per_minute=MAX_LEAK_KB_PER_MINUTE,
                                max_end_drop_kb=MAX_END_DROP_KB,
                                min_true_free_kb=MIN_TRUE_FREE_KB,
                                min_largest_block_kb=MIN_LARGEST_BLOCK_KB,
                                min_arena1_kb=MIN_ARENA1_KB,
                                max_probe_gap_seconds=MAX_PROBE_GAP_SECONDS,
                                min_mem2_carve_free_kb=MIN_MEM2_CARVE_FREE_KB,
                                min_mem2_carve_largest_allocatable_bytes=MIN_MEM2_CARVE_LARGEST_BYTES,
                                max_fordblks_growth_kb_per_minute=MAX_HOLES_GROWTH_KB_PER_MINUTE,
                                max_heartbeat_gap_seconds=MAX_HEARTBEAT_GAP_SECONDS,
                                max_terminal_slack_seconds=MAX_TERMINAL_SLACK_SECONDS,
                                baseline_minutes=BASELINE_MINUTES, end_minutes=END_MINUTES,
                                min_postwarmup_minutes=MIN_POSTWARMUP_MINUTES))

    def complete_error(self):
        errors = self.report()["errors"]
        return "; ".join(errors) if errors else None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("telemetry", type=Path, help="run heartbeat NDJSON")
    parser.add_argument("--duration", type=float, required=True, help="requested run seconds")
    parser.add_argument("--run-id", required=True, help="exact target run identity")
    parser.add_argument("--expected-build", required=True, help="exact embedded build ID")
    parser.add_argument("--profile", required=True, help="exact target profile")
    args = parser.parse_args()
    judge = LeakJudge(args.duration)
    try:
        with args.telemetry.open(encoding="utf-8-sig") as source:
            for number, line in enumerate(source, 1):
                if not line.strip():
                    continue
                try:
                    event = json.loads(line)
                    if not isinstance(event, dict):
                        raise ValueError("object required")
                except (ValueError, TypeError):
                    judge._error(f"malformed telemetry line {number}")
                    continue
                if event.get("run_id") == args.run_id:
                    if (event.get("event") in ("heartbeat", "heap_probe", "mem2_census") and
                            (event.get("build_id") != args.expected_build or event.get("profile") != args.profile)):
                        judge._error("heartbeat/heap_probe build/profile identity missing/mismatched")
                    judge.note(event)
    except OSError as error:
        judge._error(f"cannot read telemetry: {error}")
    report = judge.report()
    report["run_id"] = args.run_id
    print(json.dumps(report, indent=2, allow_nan=False))
    return 0 if report["status"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
