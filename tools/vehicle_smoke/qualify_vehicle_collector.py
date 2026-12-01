#!/usr/bin/env python3
"""Execute a pre-reviewed offline negative inventory; never write certification.

The lead freezes the inventory BEFORE execution. It contains contract,
requirements (vehicle_negative_requirements over all sources), sources (hashed
path, kind, run_id, build_id), and cases (id, requirements, source_sha256,
mutation, expected_reason; optional hashed grade_manifest for metadata cases).
Each mutation uses a zero-based line and op=remove/set with a JSON path list,
or op=delete_line/replace_line/insert_line with literal text. Supporting sequence
edits must be explicit. No automatic resequencing, filtering or evidence repair.
This runner checks bytes and reasons; independent review authenticates sources
and checks that each mutation actually exercises its claimed requirement.
"""
import argparse
import contextlib
import hashlib
import io
import json
from pathlib import Path
import shutil
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import wii_telemetry_server as collector


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def grade(raw, source, manifest):
    """Use the live parser and completion gate, without write_result()."""
    with tempfile.TemporaryDirectory() as td, contextlib.redirect_stdout(io.StringIO()) as output:
        c = collector.Collector(collector._selftest_args(Path(td), source["run_id"],
            collector.VEHICLE_SMOKE_PROFILE, expected_build=source["build_id"],
            cw_vehicle_kind=source["kind"], vehicle_manifest=str(manifest)))
        try:
            for line in collector.vehicle_pc_tape_lines(raw):
                if not line.endswith(b"\n"):
                    c.note_bad_line(collector.VehicleSmokeError("vehicle_replay_unterminated_line"))
                    break
                if collector.ingest_telemetry_line(c, line.decode("utf-8", "strict")):
                    break
        except UnicodeError as exc:
            c.note_bad_line(exc)
        if not c.fail_reason:
            c._finish_normal("independent offline qualification")
        return dict(reason=c.fail_reason, rejected=bool(c.fail_reason),
                    functional_complete=c.vehicle_smoke.complete_error() is None,
                    failure_class=c.failure_class, output=output.getvalue())


def run(inventory_path, manifest_path, out):
    inventory_path, manifest_path, out = map(Path, (inventory_path, manifest_path, out))
    plan = collector.vehicle_json_loads(inventory_path.read_text(encoding="utf-8"))
    manifest = collector.vehicle_json_loads(manifest_path.read_text(encoding="utf-8-sig"))
    need = collector.VehicleSmokeEvidence.require
    need(manifest.get("contract") == plan.get("contract") == collector.VEHICLE_CONTRACT,
         "vehicle_negative_contract")
    sources = plan.get("sources", [])
    paths = [collector.vehicle_evidence_file(s, inventory_path.parent, "vehicle_negative_source") for s in sources]
    need(bool(paths) and not out.exists() and all(not out.resolve().is_relative_to(p.parent.resolve()) for p in paths),
         "vehicle_negative_output_isolation")
    need(plan.get("requirements") == collector.vehicle_negative_requirements(paths), "vehicle_negative_inventory")
    cases = plan.get("cases")
    need(type(cases) is list and bool(cases), "vehicle_negative_cases")
    ids = [c.get("id") for c in cases]
    need(all(type(i) is str and collector.re.fullmatch(r"[A-Za-z0-9_.-]{1,100}", i) for i in ids)
         and len(ids) == len(set(ids)), "vehicle_negative_case_id")
    source_map = {s["sha256"]: (s, p) for s, p in zip(sources, paths)}
    need(len(source_map) == len(sources), "vehicle_negative_sources")
    originals = {p: digest(p) for p in [inventory_path, manifest_path] + paths}
    # No output or negative campaign until every unmodified control passes
    # functionality/heartbeats. Missing certification prerequisites are honest.
    controls = []
    for source, path in zip(sources, paths):
        result = grade(path.read_bytes(), source, manifest_path)
        need(result["functional_complete"] and result["reason"] in
             (None, "vehicle_calibration_required", "vehicle_transfer_ack_handler_proof_required"),
             "vehicle_negative_positive_control: " + str(result["reason"]))
        controls.append(dict(source_sha256=source["sha256"], **result))
    out.mkdir(parents=True, exist_ok=False)
    def binding(path):
        return dict(path=path.name, sha256=digest(path))
    shutil.copyfile(inventory_path, out/"inventory.json")
    report = dict(contract=collector.VEHICLE_CONTRACT, status="FAIL", parser="ingest_telemetry_line",
        provenance="independent_real_wii_negative_replay", tape_sha256=sources[0]["sha256"],
        source_sha256=manifest["source_sha256"], collector_sha256=digest(collector.__file__),
        inventory=binding(out/"inventory.json"), sources=[], positive_controls=controls, cases=[])
    for index, (source, path) in enumerate(zip(sources, paths)):
        copy = out/("source-%d.ndjson" % index)
        shutil.copyfile(path, copy)
        report["sources"].append(dict(source, **binding(copy)))
    for case in cases:
        source, path = source_map[case["source_sha256"]]
        raw = collector.vehicle_negative_mutate(path.read_bytes(), case["mutation"])
        derived = out/(case["id"]+".ndjson")
        derived.write_bytes(raw)
        grade_manifest = manifest_path
        if "grade_manifest" in case:
            grade_manifest = collector.vehicle_evidence_file(case["grade_manifest"], inventory_path.parent,
                                                              "vehicle_negative_grade_manifest")
            originals[grade_manifest] = digest(grade_manifest)
            shutil.copyfile(grade_manifest, out/(case["id"]+".manifest.json"))
        result = grade(raw, source, grade_manifest)
        log = out/(case["id"]+".log.json")
        result.update(case_id=case["id"], input_sha256=digest(derived), collector_sha256=report["collector_sha256"])
        log.write_text(json.dumps(result, indent=2)+"\n", encoding="utf-8")
        retained = dict(case, input=binding(derived), log=binding(log),
                        rejected=result["rejected"], reason=result["reason"])
        if "grade_manifest" in case:
            retained["grade_manifest_receipt"] = binding(out/(case["id"]+".manifest.json"))
        report["cases"].append(retained)
    try:
        need(all(digest(p) == sha for p, sha in originals.items()), "vehicle_negative_source_changed")
        collector.vehicle_negative_report_check(report, out, report["tape_sha256"])
        report["status"] = "PASS"
    except (ValueError, TypeError, KeyError, OSError) as exc:
        report["error"] = str(exc)
    # This filename is never accepted as a run certification verdict.
    (out/"negative-report.json").write_text(json.dumps(report, indent=2)+"\n", encoding="utf-8")
    return 0 if report["status"] == "PASS" else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inventory", required=True)
    parser.add_argument("--manifest", required=True)
    parser.add_argument("--out", required=True, help="new directory outside all source run directories")
    args = parser.parse_args()
    try:
        return run(args.inventory, args.manifest, args.out)
    except (ValueError, TypeError, KeyError, OSError) as exc:
        print(str(exc), file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
