#!/usr/bin/env python3
"""VEH-MAN13: prepare an explicitly UNPROVEN packet for lead/Fable review.

No reviewed flags, calibration qualification or hardware PASS are generated.
The ordinary make_vehicle_manifest.py remains the final reviewed generator.
"""
import argparse
import contextlib
import hashlib
import io
import json
from pathlib import Path
import re
import shutil
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import wii_telemetry_server as collector


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def write(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8", newline="\n")


def grade(raw, run_id, build_id, kind):
    # No invented manifest or review assertions. Functional gates are live;
    # a healthy control ends at vehicle_manifest_required, never PASS.
    with tempfile.TemporaryDirectory() as td, contextlib.redirect_stdout(io.StringIO()):
        c = collector.Collector(collector._selftest_args(Path(td), run_id,
            collector.VEHICLE_SMOKE_PROFILE, expected_build=build_id, cw_vehicle_kind=kind))
        for line in collector.vehicle_pc_tape_lines(raw):
            if collector.ingest_telemetry_line(c, line.decode("utf-8", "strict")):
                break
        if not c.fail_reason:
            c._finish_normal("UNPROVEN offline manifest preparation")
        return dict(reason=c.fail_reason, functional_error=c.vehicle_smoke.complete_error(),
                    summary=c.vehicle_smoke.summary(), certification=False)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--job", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    a = ap.parse_args()
    repo = Path(__file__).resolve().parents[2]
    contract = repo / "docs/CONTRACT-v1.3.md"
    contract_sha = "c9f330bceaad68a3b3ca78034f1f4171f2ecc761febfea891e2a1ab7fd3c21c6"
    checker_sha = "2e64a6aaf3a6b93f6fe4ae6d963910f879a9589bd4577a4f6a269c59f4cb3b00"
    if sha(contract) != contract_sha or sha(collector.__file__) != checker_sha:
        sys.exit("STOP: contract/checker pin mismatch")
    retained = a.job / "wii/keep-ab461db21-testprof"
    dol = retained / "CaveWii_v2-testprof.dol"
    dol_md5 = "395c5ed489e9beaf8d798635d1263127"
    if hashlib.md5(dol.read_bytes()).hexdigest() != dol_md5:
        sys.exit("STOP: TEST DOL MD5 mismatch")
    stamps = set(re.findall(rb"CaveWii \(impl\. B1\.7\.3\) ([A-Za-z0-9_.+-]{1,63})", dol.read_bytes()))
    if stamps != {b"ab461db_11.16-testprof"}:
        sys.exit("STOP: TEST DOL stamp mismatch")
    a.out.mkdir(parents=True, exist_ok=False)
    # Hash retained working-tree bytes, not the stale b62 index listing.
    files = sorted(p for p in (retained / "source").rglob("*") if p.is_file())
    files += [retained / name for name in ("Makefile", "VERSION")]
    freeze = a.out / "source-freeze.json"
    write(freeze, dict(status="unproven", retained_tree=str(retained), release_sha256=sha(dol),
        limitation="Lead must authenticate retained source/build provenance; hashing is not build reproduction.",
        files={p.relative_to(retained).as_posix(): sha(p) for p in files}))
    controls = []
    fixture_hashes = set()
    for kind in ("cart", "pig"):
        run = a.job / ("wii/b57_" + kind + "1")
        tape = run / "vehicle-wire.ndjson"
        verdict = json.loads((run / "FAIL.json").read_text(encoding="utf-8"))
        raw = tape.read_bytes()
        rows = []
        for line in raw.splitlines():
            try:
                row = json.loads(line)
            except ValueError:
                continue  # Inventory only; grade below receives ALL original bytes.
            if type(row) is dict:
                rows.append(row)
        ready = next(r for r in rows if r.get("event") == "vehicle_smoke.rig_ready")
        fixture_hashes.add(ready["fixture_hash"])
        result = grade(raw, ready["run_id"], ready["build_id"], kind)
        controls.append(dict(path=str(tape), sha256=sha(tape), kind=kind,
            original_reason=verdict.get("reason"), actual_build=ready["build_id"], result=result))
    if len(fixture_hashes) != 1:
        sys.exit("STOP: retained runtime fixture readbacks differ")
    fixture_hash = fixture_hashes.pop()
    evidence = a.out / "geometry-evidence.json"
    write(evidence, dict(status="unproven", fixture_hash=fixture_hash, controls=controls,
        historical_geometry_log=dict(path=str(a.job / "merge/FV10-B.log"),
                                     sha256=sha(a.job / "merge/FV10-B.log")),
        limitations=["Historical r10 PC proof is not a fresh #38 geometry proof.",
                     "Runtime readback is from #57, not #38; lead must establish layout equivalence.",
                     "b57_pig1 original failure is retained; it cannot be repaired/relabelled."]))
    geometry = dict(contract=collector.VEHICLE_CONTRACT, source_sha256=sha(freeze),
        fixture_hash=fixture_hash, kinds={k: dict(reviewed=False, transfer_mode="fixture_request",
            path=evidence.name, sha256=sha(evidence)) for k in collector.VS_KINDS})
    receipt = a.out / "geometry-receipt.json"
    write(receipt, geometry)
    kinds = {}
    for kind in collector.VS_KINDS:
        config = a.out / (kind + "-config.json")
        shutil.copyfile(a.job / ("wii/b62/manifest/" + config.name), config)
        kinds[kind] = dict(transfer_mode="fixture_request", geometry_proven=False,
                          config_path=config.name, config_sha256=sha(config))
    manifest = dict(contract=collector.VEHICLE_CONTRACT, status="unproven",
        build_id="ab461db_11.16-testprof", release_sha256=sha(dol), source_sha256=sha(freeze),
        collector_sha256=sha(collector.__file__), fixture_hash=fixture_hash, kinds=kinds,
        geometry_receipt=dict(path=receipt.name, sha256=sha(receipt)))
    write(a.out / "vehicle-manifest.json", manifest)
    # A small, explicitly incomplete real-tape diagnostic, never qualification.
    # Each input is derived separately; original bytes are never rewritten.
    cart = controls[0]
    raw = Path(cart["path"]).read_bytes()
    lines = raw.splitlines(keepends=True)
    cases = []
    mutations = (("done_missing", "profile_done", "delete_line", None, None,
                  "vehicle_missing_profile_done"),
                 ("run_ok_missing", "vehicle_smoke.run_ok", "delete_line", None, None,
                  "vehicle_profile_done_before_drain"),
                 ("barrier_corrupt", "vehicle_smoke.barrier_release", "set", "active_update", 999,
                  "vehicle_first_retry_pass"),
                 ("sequence_gap", "vehicle_smoke.run_start", "set", "seq", 2,
                  "vehicle_seq_gap"))
    for name, event, op, key, value, expected in mutations:
        for index, line in enumerate(lines):
            try:
                row = json.loads(line)
            except ValueError:
                continue
            if type(row) is dict and row.get("event") == event:
                break
        else:
            raise ValueError("missing mutation target: " + event)
        derived = list(lines)
        if op == "delete_line":
            del derived[index]
        else:
            row[key] = value
            derived[index] = (json.dumps(row, separators=(",", ":")) + "\n").encode()
        path = a.out / (name + ".ndjson")
        path.write_bytes(b"".join(derived))
        result = grade(path.read_bytes(), controls[0]["result"]["summary"]["run_id"],
                       cart["actual_build"], "cart")
        cases.append(dict(id=name, source_sha256=cart["sha256"], line=index, op=op,
            key=key, value=value, expected_reason=expected, reason=result["reason"],
            matched=result["reason"] == expected, input=dict(path=path.name, sha256=sha(path))))
    # Explicitly NOT the qualification report schema: no false PASS/provenance.
    write(a.out / "negative-report.json", dict(contract=collector.VEHICLE_CONTRACT,
        status="unproven", collector_sha256=sha(collector.__file__), controls=controls,
        cases=cases, gaps=["Independent pre-reviewed full section-6.3 inventory and campaign missing.",
                       "Lead/Fable source, geometry and calibration review pending.",
                       "Production source-bound transfer ACK handler proof missing."]))
    try:
        collector.vehicle_manifest(a.out / "vehicle-manifest.json", "cart", manifest["build_id"], str(dol))
    except collector.VehicleSmokeError as exc:
        write(a.out / "dry-check.json", dict(status="unproven", accepted=False, reason=str(exc)))
    else:
        raise AssertionError("unreviewed packet unexpectedly admitted")
    if (sha(contract) != contract_sha or sha(collector.__file__) != checker_sha
            or hashlib.md5(dol.read_bytes()).hexdigest() != dol_md5):
        sys.exit("STOP: contract/checker/DOL changed during preparation")
    print("Prepared unproven packet; no staging eligibility or certification: " + str(a.out))


if __name__ == "__main__":
    main()
