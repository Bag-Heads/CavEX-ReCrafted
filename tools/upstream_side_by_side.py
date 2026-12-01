"""B5 stopped-game fixture: upstream bytes are data, never launched or imported.

Uses the existing Stage transport and a per-request fixture envelope. Receipts
contain hashes only. Source bytes stay outside the checkout/release artifacts.
"""
import argparse
import json
import os
import re
import time
from pathlib import Path

from new_player_card import atomic_json, inventory, validate_remote_tree
from new_player_fixtures import StageReadTruncated, StageTransport, remote_read, safe, sha


# Shared by fresh OutRoot directories; receipts must survive a failed run.
PENDING_ROOT = Path(__file__).resolve().parents[1] / "tmp/upstream-side-by-side-pending"


def pending_path(stage):
    identity = json.dumps([stage.host.casefold(), stage.device, stage.port]).encode()
    return safe(PENDING_ROOT) / (sha(identity) + ".json")


def wait_for_stage(stage, seconds):
    deadline = time.monotonic() + seconds
    while True:
        try:
            with stage.connection():  # Existing HELLO, capabilities and AUTH.
                return
        except (OSError, StageReadTruncated):
            if time.monotonic() >= deadline:
                raise
            time.sleep(max(0, min(1, deadline - time.monotonic())))


class UpstreamTransport(StageTransport):
    def __init__(self, host, device="sd", port=39019):
        super().__init__(host, device, port)
        self.saves_root = device + ":/apps/cavex"
        self.root_selector = "upstream_app" if device == "sd" else self.saves_root

    def send(self, sock, command):
        if command.startswith(("CWSTAGE4 ", "CWDELETE1 ")):
            command = "CWB5FIXTURE1 " + command
        super().send(sock, command)

    def saves_tree(self):
        return super().saves_tree(allow_missing=True)


def local_inputs(source, manifest):
    source, manifest = safe(source), safe(manifest)
    hashes = json.loads(manifest.read_text(encoding="utf-8-sig"))
    if not isinstance(hashes, dict) or not hashes:
        raise ValueError("upstream manifest must contain file SHA256 entries")
    expected = {}
    for name, digest in hashes.items():
        if not name.startswith("apps/cavex/") or not isinstance(digest, str) or not re.fullmatch("[0-9a-f]{64}", digest):
            raise ValueError("invalid upstream manifest entry")
        relative = name[len("apps/cavex/"):]
        StageTransport.validate_path("sd:/apps/cavex/" + relative)
        expected[relative] = digest
    actual = inventory(source)
    if {n: d for n, d in actual.items() if d is not None} != expected:
        raise ValueError("upstream source/manifest file count, path or SHA256 mismatch")
    entries = {n: dict(sha256=d, bytes=0 if d is None else (source / n).stat().st_size)
               for n, d in actual.items()}
    validate_remote_tree(entries)
    if any("~" in n or n.casefold().endswith(".tmp") or n.rsplit("/", 1)[-1].casefold() == "b5-empty-dir" for n in entries):
        raise ValueError("upstream fixture collides with Stage scratch paths")
    return source, entries


def scan(stage):
    entries = remote_read(stage, "saves_tree")
    if entries is None:
        return None
    validate_remote_tree(entries, stage.device)
    # Recompute every hash on the PC from FETCH, rather than trusting a listing.
    for name, entry in sorted(entries.items()):
        if entry["sha256"] is not None:
            data = remote_read(stage, "fetch", stage.saves_root + "/" + name)
            if data is None or len(data) != entry["bytes"] or sha(data) != entry["sha256"]:
                raise ValueError("upstream FETCH hash/size mismatch: " + name)
    if remote_read(stage, "saves_tree") != entries:
        raise ValueError("upstream changed during inventory")
    return entries


def load(stage, receipt, run_id):
    record = json.loads((receipt / "before.json").read_text(encoding="utf-8"))
    if (record["host"], record["device"], record["port"], record["run_id"]) != (stage.host, stage.device, stage.port, run_id):
        raise ValueError("upstream fixture receipt identity mismatch")
    validate_remote_tree(record["expected"], stage.device)
    pending = pending_path(stage)
    if pending.exists() and json.loads(pending.read_text(encoding="utf-8")) != dict(receipt=str(safe(receipt)), run_id=run_id):
        raise ValueError("upstream unfinished receipt belongs to another run")
    return record


def prepare(stage, source, manifest, receipt, run_id):
    source, expected = local_inputs(source, manifest)
    receipt = safe(receipt)
    if receipt == source or source in receipt.parents or receipt in source.parents:
        raise ValueError("upstream receipt and source must be disjoint")
    pending = pending_path(stage)
    if pending.exists():
        raise ValueError("upstream unfinished receipt: " + pending.read_text(encoding="utf-8"))
    # A fresh receipt prevents adopting an old fixture as this run's property.
    receipt.mkdir(parents=True, exist_ok=False)
    before = scan(stage)
    if before is not None and before != expected:
        raise ValueError("pre-existing upstream differs; no writes authorized")
    record = dict(host=stage.host, device=stage.device, port=stage.port,
                  run_id=run_id, placed=before is None, before=before, expected=expected)
    pending.parent.mkdir(parents=True, exist_ok=True)
    with pending.open("x", encoding="utf-8") as output:
        json.dump(dict(receipt=str(receipt), run_id=run_id), output)
        output.flush()
        os.fsync(output.fileno())
    atomic_json(receipt / "before.json", record)  # Ownership precedes every write.
    if before is None:
        for name, entry in sorted(expected.items()):
            if entry["sha256"] is not None:
                data = (source / name).read_bytes()
                if sha(data) != entry["sha256"]:
                    raise ValueError("upstream source changed during placement: " + name)
                stage.put(stage.saves_root + "/" + name, data)
        # Existing Stage PUT creates parents; a temporary file represents each
        # empty leaf directory, including hidden ones, without a new transport.
        for name, entry in sorted(expected.items()):
            if entry["sha256"] is None and not any(n.startswith(name + "/") for n in expected):
                marker = stage.saves_root + "/" + name + "/b5-empty-dir"
                stage.put(marker, b"")
                stage.delete(marker, "file")
    if scan(stage) != expected:
        raise ValueError("upstream placement readback mismatch")
    atomic_json(receipt / "placed.json", dict(status="PASS", run_id=run_id, entries=expected))


def verify(stage, receipt, run_id):
    record = load(stage, receipt, run_id)
    actual = scan(stage)
    expected = record["expected"]
    result = dict(status="PASS" if actual == expected else "FAIL", run_id=run_id,
                  expected_files=sum(e["sha256"] is not None for e in expected.values()),
                  actual_files=None if actual is None else sum(e["sha256"] is not None for e in actual.values()),
                  entries=actual,
                  differences=sorted(n for n in expected.keys() | (actual or {}).keys()
                                     if expected.get(n) != (actual or {}).get(n)))
    atomic_json(receipt / "after.json", result)
    if actual != expected:
        raise ValueError("upstream changed: " + ", ".join(result["differences"]))
    return result


def cleanup(stage, receipt, run_id):
    record = load(stage, receipt, run_id)
    if not record["placed"]:
        finish_cleanup(stage, receipt, run_id, False)
        return  # Never remove or restore a pre-existing upstream installation.
    expected = record["expected"]
    current = remote_read(stage, "saves_tree")
    if current is None:
        finish_cleanup(stage, receipt, run_id, True)
        return
    validate_remote_tree(current, stage.device)
    # Only recorded filenames (and PUT scratch files) are owned. Extra paths
    # survive and make final hygiene fail instead of recursively deleting them.
    owned = dict(expected)
    for name, entry in expected.items():
        if entry["sha256"] is not None:
            owned[name + ".tmp"] = entry
        elif not any(n.startswith(name + "/") for n in expected):
            owned[name + "/b5-empty-dir"] = dict(sha256=sha(b""), bytes=0)
            owned[name + "/b5-empty-dir.tmp"] = dict(sha256=sha(b""), bytes=0)
    retained = []
    for name in sorted(owned, key=lambda n: (n.count("/"), n), reverse=True):
        if name in current:
            if (current[name]["sha256"] is None) != (owned[name]["sha256"] is None):
                retained.append(name)
                continue
            if current[name]["sha256"] is not None:
                data = remote_read(stage, "fetch", stage.saves_root + "/" + name)
                if data is None or sha(data) != owned[name]["sha256"]:
                    retained.append(name)
                    continue
            elif any(n.startswith(name + "/") for n in current):
                continue  # A retained or unowned child makes the directory unowned.
            stage.delete(stage.saves_root + "/" + name,
                         "dir" if current[name]["sha256"] is None else "file")
            del current[name]
    remaining = remote_read(stage, "saves_tree")
    if retained or remaining:
        retained = sorted(set(retained) | set(remaining or {}))
        atomic_json(receipt / "cleanup.json", dict(status="FAIL", run_id=run_id, retained=retained))
        raise ValueError("upstream cleanup retained changed/unowned paths: " + ", ".join(retained))
    stage.delete(stage.saves_root, "dir")
    if remote_read(stage, "saves_tree") is not None:
        raise ValueError("upstream cleanup root remains")
    finish_cleanup(stage, receipt, run_id, True)


def finish_cleanup(stage, receipt, run_id, restored_absent):
    atomic_json(receipt / "cleanup.json", dict(status="PASS", run_id=run_id, restored_absent=restored_absent))
    pending_path(stage).unlink(missing_ok=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("phase", choices=("prepare", "wait", "verify", "cleanup"))
    p.add_argument("--remote", required=True)
    p.add_argument("--device", choices=("sd", "usb"), default="sd")
    p.add_argument("--port", type=int, default=39019)
    p.add_argument("--receipt", type=Path, required=True)
    p.add_argument("--run-id", required=True)
    p.add_argument("--source", type=Path)
    p.add_argument("--manifest", type=Path)
    p.add_argument("--wait-seconds", type=int, default=600)
    a = p.parse_args()
    stage = UpstreamTransport(a.remote, a.device, a.port)
    if a.phase == "prepare":
        if not a.source or not a.manifest:
            p.error("prepare requires --source and --manifest")
        prepare(stage, a.source, a.manifest, a.receipt, a.run_id)
    elif a.phase == "wait":
        wait_for_stage(stage, a.wait_seconds)
    elif a.phase == "verify":
        verify(stage, a.receipt, a.run_id)
    else:
        cleanup(stage, a.receipt, a.run_id)
    print("PASS upstream " + a.phase)


if __name__ == "__main__":
    main()
