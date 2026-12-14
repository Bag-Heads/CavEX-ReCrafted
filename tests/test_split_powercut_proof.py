#!/usr/bin/env python3
"""Unit tests for tools/split_powercut_proof.py grading logic."""

import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "tools"))
import split_powercut_proof as spp  # noqa: E402


def _valid_receipt(run_id="cut_1"):
    samples = []
    t = 100.0
    for i in range(13):
        req_t = t + i * 1.0
        resp_t = req_t + 0.05
        out = False if i < 12 else True
        pwr = 0.0 if not out else 12.5
        samples.append(
            {
                "request_t": req_t,
                "t": resp_t,
                "wall": 1700000000.0 + i,
                "output": out,
                "apower": pwr,
                "raw": {"output": out, "apower": pwr},
            }
        )
    return {
        "schema": 1,
        "action": "pickup_hard_cycle",
        "run_id": run_id,
        "completed": True,
        "errors": [],
        "off_request_t": 99.8,
        "off_set_t": 99.9,
        "on_request_t": 111.8,
        "on_set_t": 111.9,
        "press_attempt_t": 112.5,
        "press_done_t": 113.0,
        "samples": samples,
    }


def _valid_cut_events(bid="abc1234_12.10", run_id="cut_1"):
    return [
        {"event": "boot", "build_id": bid, "run_id": run_id},
        {
            "event": "travel_checkpoint",
            "seq": 3,
            "reason": "guest_travel",
            "ok": True,
            "secondary_worlds_us": 1500000,
            "chunk_save_us": 140000,
            "region_sync_us": 300000,
            "level_dat_us": 65000,
            "published_chunks": 66,
            "up_ms": 100000,
            "build_id": bid,
            "run_id": run_id,
        },
        {
            "event": "heartbeat",
            "build_id": bid,
            "run_id": run_id,
            "up_ms": 101000,
            "server_time": 1437,
            "srv_dim_host": 0,
            "srv_dim_guest": -1,
            "dims_active": True,
            "save_fail_n": 0,
            "world_loaded": True,
        },
    ]


def _valid_reload_events(bid="abc1234_12.10", run_id="rel_1"):
    return [
        {"event": "boot", "build_id": bid, "run_id": run_id},
        {
            "event": "heartbeat",
            "build_id": bid,
            "run_id": run_id,
            "up_ms": 120000,
            "server_time": 1450,
            "srv_dim_host": 0,
            "srv_dim_guest": -1,
            "dims_active": True,
            "save_fail_n": 0,
            "world_loaded": True,
        },
        {
            "event": "chunk_cost",
            "run_id": run_id,
            "stages": [
                {"n": "load_disk_ow", "c": 42},
                {"n": "load_disk_nether", "c": 29},
            ],
        },
        {"event": "profile_done", "status": "ok", "build_id": bid, "run_id": run_id},
    ]


def main():
    boot_trace = "phase=shutdown_server_done detail=undo_buf=7/0 chest_buf=7/0 sign_buf=7/0\n"
    ret_ok = {"status": "PASS"}

    # 1. Clean PASS
    ok, v = spp.grade_split_powercut(
        _valid_cut_events(), _valid_receipt(), _valid_reload_events(),
        "New World 88", "New World 88", "cut_1", "rel_1",
        expected_build_id="abc1234_12.10",
        reload_return_pass=ret_ok,
        reload_boot_trace=boot_trace,
    )
    assert ok and v["status"] == "PASS", v

    # 2. Reject profile_done on cut leg
    cut_clean = _valid_cut_events() + [{"event": "profile_done", "status": "ok", "run_id": "cut_1"}]
    ok, v = spp.grade_split_powercut(
        cut_clean, _valid_receipt(), _valid_reload_events(),
        "New World 88", "New World 88", "cut_1", "rel_1",
        reload_return_pass=ret_ok, reload_boot_trace=boot_trace,
    )
    assert not ok and any("profile_done" in e for e in v["errors"]), v

    # 3. Reject reload profile_done status != "ok" (including "fail" or missing status)
    rel_fail = _valid_reload_events()
    rel_fail[-1]["status"] = "fail"
    ok, v = spp.grade_split_powercut(
        _valid_cut_events(), _valid_receipt(), rel_fail,
        "New World 88", "New World 88", "cut_1", "rel_1",
        reload_return_pass=ret_ok, reload_boot_trace=boot_trace,
    )
    assert not ok and any("profile_done status" in e for e in v["errors"]), v

    # 4. Reject missing RETURN-PASS (fail-closed)
    ok, v = spp.grade_split_powercut(
        _valid_cut_events(), _valid_receipt(), _valid_reload_events(),
        "New World 88", "New World 88", "cut_1", "rel_1",
        reload_return_pass=None, reload_boot_trace=boot_trace,
    )
    assert not ok and any("RETURN-PASS" in e for e in v["errors"]), v

    # 5. Reject missing X5 boot trace (fail-closed)
    ok, v = spp.grade_split_powercut(
        _valid_cut_events(), _valid_receipt(), _valid_reload_events(),
        "New World 88", "New World 88", "cut_1", "rel_1",
        reload_return_pass=ret_ok, reload_boot_trace="",
    )
    assert not ok and any("X5" in e for e in v["errors"]), v

    # 6. Reject mismatched telemetry run_id
    ok, v = spp.grade_split_powercut(
        _valid_cut_events(run_id="wrong_cut"), _valid_receipt(), _valid_reload_events(),
        "New World 88", "New World 88", "cut_1", "rel_1",
        reload_return_pass=ret_ok, reload_boot_trace=boot_trace,
    )
    assert not ok and any("run_ids" in e for e in v["errors"]), v

    # 7. Reject missing load_disk_nether
    rel_no_nether = _valid_reload_events()
    rel_no_nether[2]["stages"][1]["c"] = 0
    ok, v = spp.grade_split_powercut(
        _valid_cut_events(), _valid_receipt(), rel_no_nether,
        "New World 88", "New World 88", "cut_1", "rel_1",
        reload_return_pass=ret_ok, reload_boot_trace=boot_trace,
    )
    assert not ok and any("load_disk_nether" in e for e in v["errors"]), v

    # 8. Reject rolled-back server_time even when cut_server_time <= 400
    cut_early = _valid_cut_events()
    cut_early[2]["server_time"] = 300
    rel_rollback = _valid_reload_events()
    rel_rollback[1]["server_time"] = 10
    rel_rollback.insert(2, dict(rel_rollback[1], server_time=500))
    ok, v = spp.grade_split_powercut(
        cut_early, _valid_receipt(), rel_rollback,
        "New World 88", "New World 88", "cut_1", "rel_1",
        reload_return_pass=ret_ok, reload_boot_trace=boot_trace,
    )
    assert not ok and any("initial server_time" in e for e in v["errors"]), v

    # 9. Reject short RTC gap (< 10 s)
    rel_short = _valid_reload_events()
    rel_short[1]["up_ms"] = 105000
    ok, v = spp.grade_split_powercut(
        _valid_cut_events(), _valid_receipt(), rel_short,
        "New World 88", "New World 88", "cut_1", "rel_1",
        reload_return_pass=ret_ok, reload_boot_trace=boot_trace,
    )
    assert not ok and any("RTC up_ms gap" in e for e in v["errors"]), v

    # 10. Reject bad Shelly receipt
    ok, v = spp.grade_split_powercut(
        _valid_cut_events(), _valid_receipt(run_id="other_run"), _valid_reload_events(),
        "New World 88", "New World 88", "cut_1", "rel_1",
        reload_return_pass=ret_ok, reload_boot_trace=boot_trace,
    )
    assert not ok and any("Shelly receipt" in e for e in v["errors"]), v

    # 11. Reject X5 write-buffer fallback
    ok, v = spp.grade_split_powercut(
        _valid_cut_events(), _valid_receipt(), _valid_reload_events(),
        "New World 88", "New World 88", "cut_1", "rel_1",
        reload_return_pass=ret_ok,
        reload_boot_trace="detail=undo_buf=7/1 chest_buf=7/0 sign_buf=7/0\n",
    )
    assert not ok and any("X5" in e for e in v["errors"]), v

    # 12. Reject unsafe world_name
    assert spp._validate_world_name("-BadFlag") is not None
    assert spp._validate_world_name("New World 88") is None

    print("PASS test_split_powercut_proof: 12/12 positive and negative grading checks passed")


if __name__ == "__main__":
    main()
