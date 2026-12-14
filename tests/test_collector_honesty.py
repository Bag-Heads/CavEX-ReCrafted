#!/usr/bin/env python3
"""RED->GREEN regression tests for docs/audit_2026-12-04.md §1.3 & §2:
  1. StressHealthTracker.threshold_error must FAIL closed when ANY armed
     threshold metric (MEM1 free, MEM2 largest free, longest freeze,
     save_fail_n, connected ratio) is missing from telemetry (None).
  2. SPLIT_SEP_PROFILES thresholds must enforce realistic 240 s separation
     floors (800 blk OW / 250 blk Nether / 100 OW + 120 Nether dual) tested
     against real SplitSepEvidence field names (p0_dim / p1_dim), AND
     AnchorEvidence must enforce every individual near/far/storage clause
     (including bool rejection) instead of waiving protocol validation.
"""

import argparse
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import wii_telemetry_server as wts  # noqa: E402


def _args(**overrides) -> argparse.Namespace:
    base = dict(
        min_mem1_free_kb=0,
        min_mem2_largest_kb=0,
        max_freeze_ms=0,
        max_save_fails=-1,
        min_connected_ratio=0.0,
    )
    base.update(overrides)
    return argparse.Namespace(**base)


def test_missing_stress_metrics_fail_closed() -> None:
    tr = wts.StressHealthTracker()

    err = tr.threshold_error(_args(min_mem1_free_kb=4000), 0)
    assert err is not None and err[1] == "stress_mem1_missing", f"got {err!r}"

    err = tr.threshold_error(_args(min_mem2_largest_kb=2000), 0)
    assert err is not None and err[1] == "stress_mem2_missing", f"got {err!r}"

    err = tr.threshold_error(_args(max_freeze_ms=1000), 0)
    assert err is not None and err[1] == "stress_freeze_missing", f"got {err!r}"

    err = tr.threshold_error(_args(max_save_fails=0), None)
    assert err is not None and err[1] == "stress_save_fail_missing", f"got {err!r}"

    err = tr.threshold_error(_args(min_connected_ratio=0.95), 0)
    assert err is not None and err[1] == "stress_connected_missing", f"got {err!r}"

    # None max_save_fails must be treated as disarmed (no TypeError)
    assert tr.threshold_error(_args(max_save_fails=None), None) is None

    # Populated healthy metrics PASS
    tr.mem1_free_min_kb = 5500
    tr.mem2_carve_largest_min_kb = 4000
    tr.longest_freeze_ms = 250.0
    tr.post_load_beats = 100
    tr.post_load_connected_beats = 99
    assert tr.threshold_error(
        _args(
            min_mem1_free_kb=4000,
            min_mem2_largest_kb=2000,
            max_freeze_ms=1000,
            max_save_fails=0,
            min_connected_ratio=0.95,
        ),
        0,
    ) is None

    # Disarmed thresholds PASS even when metrics are None
    assert wts.StressHealthTracker().threshold_error(_args(), None) is None


def test_split_sep_thresholds_and_protocol_gate() -> None:
    ow = wts.PROFILES["split_sep_ow_6m"]
    ne = wts.PROFILES["split_sep_nether_6m"]
    du = wts.PROFILES["split_sep_dual_6m"]

    assert ow["min_sep_blocks"] >= 800, f"OW min_sep_blocks too low: {ow}"
    assert ne["min_sep_blocks"] >= 250, f"Nether min_sep_blocks too low: {ne}"
    assert du["min_p0_travel"] >= 100 and du["min_p1_travel"] >= 120, (
        f"Dual travel floors too low: {du}"
    )

    # OW: 799 fails specifically on "800", 800 passes (real p0_dim/p1_dim keys!)
    ev_ow_low = wts.SplitSepEvidence("split_sep_ow_6m")
    ev_ow_low.note_heartbeat({
        "sep_blocks": 799, "p0_travel": 400, "p1_travel": 399,
        "p0_dim": 0, "p1_dim": 0, "oom": 0,
    })
    err = ev_ow_low.complete_error()
    assert err is not None and "800" in err, f"Expected 800-block OW failure, got {err!r}"

    ev_ow_ok = wts.SplitSepEvidence("split_sep_ow_6m")
    ev_ow_ok.note_heartbeat({
        "sep_blocks": 800, "p0_travel": 400, "p1_travel": 400,
        "p0_dim": 0, "p1_dim": 0, "oom": 0,
    })
    assert ev_ow_ok.complete_error() is None, f"800-block OW should PASS, got {ev_ow_ok.complete_error()!r}"

    # Nether: 249 fails specifically on "250", 250 passes
    ev_ne_low = wts.SplitSepEvidence("split_sep_nether_6m")
    ev_ne_low.note_heartbeat({
        "sep_blocks": 249, "p0_travel": 125, "p1_travel": 124,
        "p0_dim": -1, "p1_dim": -1, "oom": 0,
    })
    err = ev_ne_low.complete_error()
    assert err is not None and "250" in err, f"Expected 250-block Nether failure, got {err!r}"

    ev_ne_ok = wts.SplitSepEvidence("split_sep_nether_6m")
    ev_ne_ok.note_heartbeat({
        "sep_blocks": 250, "p0_travel": 125, "p1_travel": 125,
        "p0_dim": -1, "p1_dim": -1, "oom": 0,
    })
    assert ev_ne_ok.complete_error() is None

    # Dual: p1_travel=119 fails specifically on "120", p0=100 & p1=120 passes
    ev_du_low = wts.SplitSepEvidence("split_sep_dual_6m")
    ev_du_low.note_heartbeat({
        "sep_blocks": 0, "p0_travel": 100, "p1_travel": 119,
        "p0_dim": 0, "p1_dim": -1, "oom": 0,
    })
    err = ev_du_low.complete_error()
    assert err is not None and "120" in err, f"Expected 120-block Nether travel failure, got {err!r}"

    ev_du_ok = wts.SplitSepEvidence("split_sep_dual_6m")
    ev_du_ok.note_heartbeat({
        "sep_blocks": 0, "p0_travel": 100, "p1_travel": 120,
        "p0_dim": 0, "p1_dim": -1, "oom": 0,
    })
    assert ev_du_ok.complete_error() is None

    # AnchorEvidence split_sep protocol check: test EACH field individually + bools!
    base_hb = {
        **wts.PC_POOL_EVIDENCE,
        "anchor_measuring": True,
        "anchor_ready": True,
        "anchor_ready_streak": 3,
        "anchor_sep": 0,
        "anchor_ms": 1000,
        "anchor_frame_total": 1,
        "anchor_frame_dropped": 0,
        "anchor_frame_us": [16667],
        "tick_backlog": 0,
        "anchor_load_carve_min": 5000,
        "anchor_run_carve_min": 5000,
        "anchor_near_owed": [0, 0],
        "server_time": 20,
        "oom": 0, "spill": 0, "mesh_trunc": 0,
        "anchor_load_faults": [0, 0, 0],
        "anchor_run_faults": [0, 0, 0],
        "anchor_far_mesh_pending": [0, 0],
        "near_missing": 0, "near_mesh_pending": 0, "far_missing": 0,
        "anchor_missing": [0, 0], "anchor_mesh_pending": [0, 0],
        "anchor_far_missing": [0, 0],
        "anchor_oldest": [0, 0], "anchor_far_max": [0, 0],
        "near_radius": 4,
        "far_view_distance": 0,
        "far_storage": 1,
    }
    for bad_fields in (
        {"near_radius": 1},
        {"near_radius": None},
        {"near_radius": True},
        {"far_view_distance": -1},
        {"far_view_distance": False},
        {"far_storage": 2},
        {"far_storage": True},
    ):
        ae = wts.AnchorEvidence("split_sep_ow_6m")
        ae.note(dict(base_hb, **bad_fields))
        assert ae.error is not None and "split_sep hardware protocol" in ae.error, (
            f"Expected split_sep protocol failure for {bad_fields}, got {ae.error!r}"
        )

    for ok_fields in (
        {"near_radius": 2, "far_view_distance": 0, "far_storage": 0},
        {"near_radius": 4, "far_view_distance": 6, "far_storage": 1},
    ):
        ae_ok = wts.AnchorEvidence("split_sep_ow_6m")
        ae_ok.note(dict(base_hb, **ok_fields))
        assert ae_ok.error is None, f"Valid {ok_fields} failed: {ae_ok.error}"


def test_collector_note_save_failures_wiring() -> None:
    """Verify Collector.note_save_failures -> threshold_error wiring end-to-end."""
    c = wts.Collector.__new__(wts.Collector)
    c.save_fail_seen = 0
    c.save_fail_metric_seen = False
    c.save_fail_warnings = []
    c.log = lambda *a, **kw: None
    tr = wts.StressHealthTracker()

    # Absent, bool, or negative save_fail_n must NOT mark metric seen -> fail closed
    for bad in ({}, {"save_fail_n": None}, {"save_fail_n": True}, {"save_fail_n": -1}, {"save_fail_n": "0"}):
        c.note_save_failures(bad)
    assert c.save_fail_metric_seen is False
    err = tr.threshold_error(
        _args(max_save_fails=0),
        c.save_fail_seen if c.save_fail_metric_seen else None,
    )
    assert err is not None and err[1] == "stress_save_fail_missing", f"got {err!r}"

    # Valid 0 marks metric seen and passes max_save_fails=0
    c.note_save_failures({"save_fail_n": 0, "tick": 1})
    assert c.save_fail_metric_seen is True and c.save_fail_seen == 0
    assert tr.threshold_error(
        _args(max_save_fails=0),
        c.save_fail_seen if c.save_fail_metric_seen else None,
    ) is None

    # Rising to 2 then dropping to 0 preserves high-water mark = 2 -> fails
    c.note_save_failures({"save_fail_n": 2, "tick": 2})
    c.note_save_failures({"save_fail_n": 0, "tick": 3})
    assert c.save_fail_seen == 2 and len(c.save_fail_warnings) == 1
    err = tr.threshold_error(
        _args(max_save_fails=0),
        c.save_fail_seen if c.save_fail_metric_seen else None,
    )
    assert err is not None and err[1] == "stress_save_failed", f"got {err!r}"


def main() -> int:
    failures = 0
    for fn in (
        test_missing_stress_metrics_fail_closed,
        test_split_sep_thresholds_and_protocol_gate,
        test_collector_note_save_failures_wiring,
    ):
        try:
            fn()
            print(f"  PASS {fn.__name__}")
        except AssertionError as e:
            print(f"  FAIL {fn.__name__}: {e}")
            failures += 1
    if failures:
        print(f"test_collector_honesty: {failures} FAILED")
        return 1
    print("test_collector_honesty: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
