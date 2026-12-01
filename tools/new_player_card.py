"""NPJ saves snapshot/restore, local or explicit remote Stage. Stop the game first."""
import argparse
import hashlib
import json
import os
import shutil
from pathlib import Path
import re

TUTORIALS = ("CavEX Tutorial", "CaveWii Tutorial")
REMOTE_MAX_ENTRIES = 4096
REMOTE_MAX_BYTES = 256 * 1024 * 1024
REMOTE_FILE_LIMIT = 8 * 1024 * 1024  # Stage FETCH requires strictly less.


def atomic_json(path, record):
    pending = path.with_name(path.name + ".tmp")
    with pending.open("w", encoding="utf-8") as output:
        json.dump(record, output, indent=2)
        output.flush()
        os.fsync(output.fileno())
    pending.replace(path)


def is_link(path):
    return path.is_symlink() or getattr(path, "is_junction", lambda: False)()


def inventory(root):
    result = {}
    if is_link(root) or not root.is_dir():
        raise ValueError("saves must be an existing real directory")
    for p in sorted(root.rglob("*")):
        if is_link(p):
            raise ValueError("links in saves are refused: " + str(p))
        result[p.relative_to(root).as_posix()] = (
            None if p.is_dir() else hashlib.sha256(p.read_bytes()).hexdigest())
    return result


def snapshot(saves, backup, run_id, dry_run=False):
    if is_link(saves):
        raise ValueError("saves links are refused")
    saves, backup = saves.resolve(), backup.resolve()
    if backup == saves or saves in backup.parents or backup in saves.parents:
        raise ValueError("backup and saves must be separate trees")
    before = inventory(saves)
    if dry_run:
        if backup.exists():
            raise ValueError("snapshot backup already exists")
        return
    backup.mkdir(parents=True, exist_ok=False)
    shutil.copytree(saves, backup / "saves")
    if inventory(backup / "saves") != before or inventory(saves) != before:
        raise ValueError("snapshot hash mismatch; do not run")
    (backup / "manifest.json").write_text(json.dumps(
        dict(run_id=run_id, saves=str(saves), before=before)), encoding="utf-8")


def check(backup, run_id, remote=False, allow_restored=False):
    record = json.loads((backup / "manifest.json").read_text(encoding="utf-8"))
    if (record.get("mode") == "remote") != remote:
        raise ValueError("snapshot mode mismatch; remote snapshots require --remote")
    if record["run_id"] != run_id or inventory(backup / "saves") != record["before"]:
        raise ValueError("wrong run or corrupted snapshot")
    if (backup / "restored.json").exists() and not allow_restored:
        raise ValueError("snapshot already restored; take a fresh snapshot for another run")
    return record


def child(root, name):
    if not name or name in (".", "..") or any(c in name for c in '/\\:'):
        raise ValueError("unsafe world directory")
    target = root / name
    if target.resolve().parent != root or is_link(target):
        raise ValueError("world escaped saves")
    return target


def restore(saves, backup, run_id, tape, dry_run=False):
    record = check(backup, run_id)
    if is_link(saves):
        raise ValueError("saves links are refused")
    saves = saves.resolve()
    if str(saves) != record["saves"]:
        raise ValueError("restore requires the same saves path/card")
    current = inventory(saves)  # Reject links before any recursive mutation.
    created = set()
    # FAT names are case-insensitive: compare top-level world names casefolded.
    taken = {k.replace("\\", "/").split("/")[0].casefold() for k in record["before"]}
    taken |= {t.casefold() for t in TUTORIALS}
    if tape.exists():
        for line in tape.read_text(encoding="utf-8").splitlines():
            event = json.loads(line)
            if (event.get("run_id") == run_id and event.get("event") == "npj_world"
                    and event.get("new_world") == 1):
                name = bytes.fromhex(event["directory_hex"]).decode("utf-8")
                child(saves, name)
                if name.casefold() in taken:
                    raise ValueError("created world collides with a pre-existing world")
                created.add(name)
    if dry_run:
        return
    # Only a new directory named by THIS run's world-open witness may be deleted.
    for name in sorted(created):
        target = child(saves, name)
        if target.exists():
            if not target.is_dir():
                raise ValueError("created world became a file")
            shutil.rmtree(target)
    for tutorial in TUTORIALS:
        names = [n for n, value in record["before"].items()
                 if "/" not in n and value is None and n.casefold() == tutorial.casefold()]
        if len(names) > 1:
            raise ValueError("casefold collision in tutorial snapshot")
        if not names:
            continue
        name = names[0]
        target = child(saves, name)
        if target.exists():
            shutil.rmtree(target)
        shutil.copytree(backup / "saves" / name, target)
    after = inventory(saves)
    if after != record["before"]:
        changed = sorted(k for k in set(after) | set(record["before"])
                         if k not in after or k not in record["before"]
                         or after[k] != record["before"][k])
        raise ValueError("saves hash mismatch; unowned changes retained: " + repr(changed))
    (backup / "restored.json").write_text(json.dumps(dict(
        run_id=run_id, status="PASS", removed=sorted(created),
        files=sum(v is not None for v in current.values()), hashes=after)), encoding="utf-8")


def remote_save_path(relative, device="sd"):
    from new_player_fixtures import remote_saves
    parts = relative.split("/")
    if (not relative or len(parts) > 8 or not relative.isascii()
            or any(not p or p in (".", "..") or ".." in p or p.endswith((".", " "))
                   or any(ord(c) < 32 or ord(c) == 127 or c in '\\:*?"<>|' for c in p)
                   for p in parts)):
        raise ValueError("unsafe/unsupported remote saves path: " + repr(relative))
    path = remote_saves(device) + "/" + relative
    if len(path) > 240:
        raise ValueError("remote saves path too long")
    return path


def validate_remote_tree(entries, device="sd"):
    if len(entries) > REMOTE_MAX_ENTRIES:
        raise ValueError("remote saves exceeds 4096 entries")
    folded, total = set(), 0
    for name, entry in entries.items():
        remote_save_path(name, device)
        key = name.casefold()
        if key in folded:
            raise ValueError("casefold collision in remote saves")
        folded.add(key)
        digest, size = entry["sha256"], entry["bytes"]
        if (type(size) is not int or size < 0 or size >= REMOTE_FILE_LIMIT
                or (digest is None and size != 0)
                or (digest is not None and not re.fullmatch("[0-9a-f]{64}", digest))):
            raise ValueError("invalid remote saves hash/size (file must be <8MiB)")
        total += size
        if total > REMOTE_MAX_BYTES:
            raise ValueError("remote saves exceeds 256MiB")
        parent = name.rpartition("/")[0]
        if parent and (parent not in entries or entries[parent]["sha256"] is not None):
            raise ValueError("incomplete remote saves directory listing")
    for name, entry in entries.items():
        if (entry["sha256"] is None and name.split("/")[0].casefold() in
                {t.casefold() for t in TUTORIALS}
                and not any(n.startswith(name + "/") for n in entries)):
            remote_save_path(name + "/npj-restore-dir.tmp", device)
    return entries


def remote_inventory(stage):
    from new_player_fixtures import remote_read
    return validate_remote_tree(remote_read(stage, "saves_tree"), getattr(stage, "device", "sd"))


def remote_fetch_tree(stage, entries, destination=None):
    """FETCH all files, including empty ones; compare server and host SHA256."""
    from new_player_fixtures import remote_read
    for name, entry in sorted(entries.items()):
        target = destination / name if destination else None
        if entry["sha256"] is None:
            if target: target.mkdir(parents=True, exist_ok=True)
        else:
            data = remote_read(stage, "fetch", remote_save_path(name, getattr(stage, "device", "sd")))
            if (data is None or len(data) != entry["bytes"]
                    or hashlib.sha256(data).hexdigest() != entry["sha256"]):
                raise ValueError("remote saves FETCH hash/size mismatch: " + name)
            if target:
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(data)


def remote_snapshot(host, backup, run_id, dry_run=False, transport=None, device="sd", port=39019):
    from new_player_fixtures import remote_saves, remote_transport, safe
    backup = safe(backup)
    if backup.exists() and (backup / "manifest.json").exists():
        record = remote_check(host, backup, run_id, device, port)
        stage = remote_transport(host, device, transport, port)
        expected = {n: dict(sha256=d, bytes=record["sizes"][n])
                    for n, d in record["before"].items()}
        if remote_inventory(stage) != expected:
            raise ValueError("remote saves changed since snapshot")
        return dict(status="DRY_RUN" if dry_run else "PASS", entries=len(record["before"]))
    stage = remote_transport(host, device, transport, port)
    before = remote_inventory(stage)  # All size guards before the first FETCH.
    journal = dict(mode="remote-snapshot", host=host, device=device, port=port,
                   run_id=run_id, before=before)
    if backup.exists():
        pending = backup / "snapshot-journal.json"
        if (not pending.is_file() or not (backup / "saves").is_dir()
                or json.loads(pending.read_text(encoding="utf-8")) != journal):
            raise ValueError("remote snapshot journal/source mismatch")
    elif not dry_run:
        backup.mkdir(parents=True)
        (backup / "saves").mkdir()
        atomic_json(backup / "snapshot-journal.json", journal)
    if dry_run:
        return dict(status="DRY_RUN", entries=len(before))
    remote_fetch_tree(stage, before, backup / "saves")
    hashes = {n: e["sha256"] for n, e in before.items()}
    if inventory(backup / "saves") != hashes or remote_inventory(stage) != before:
        raise ValueError("remote saves changed during snapshot")
    atomic_json(backup / "manifest.json", dict(
        mode="remote", host=host, saves=remote_saves(device), device=device, port=port, run_id=run_id,
        before=hashes, sizes={n: e["bytes"] for n, e in before.items()}))
    return dict(status="PASS", entries=len(before))


def remote_check(host, backup, run_id, device="sd", port=39019, allow_restored=False):
    from new_player_fixtures import remote_saves, safe
    backup = safe(backup)
    record = check(backup, run_id, remote=True, allow_restored=allow_restored)
    if (record.get("mode") != "remote" or record.get("host") != host
            or record.get("saves") != remote_saves(device) or record.get("device", "sd") != device
            or record.get("port", 39019) != port
            or set(record["sizes"]) != set(record["before"])):
        raise ValueError("wrong remote host/saves snapshot")
    validate_remote_tree({n: dict(sha256=d, bytes=record["sizes"][n])
                          for n, d in record["before"].items()}, device)
    return record


def remote_restore(host, backup, run_id, tape, dry_run=False, transport=None, device="sd", port=39019):
    from new_player_fixtures import remote_transport, remote_put_verified, remote_delete_verified, remote_read, safe
    backup = safe(backup)
    record = remote_check(host, backup, run_id, device, port, allow_restored=True)
    stage = remote_transport(host, device, transport, port)
    current = remote_inventory(stage)  # Preflight every name/collision before mutation.
    expected = {n: dict(sha256=d, bytes=record["sizes"][n]) for n, d in record["before"].items()}
    receipt = backup / "restored.json"
    if receipt.exists():
        result = json.loads(receipt.read_text(encoding="utf-8"))
        if (result.get("status") != "PASS" or result.get("run_id") != run_id
                or result.get("hashes") != record["before"] or current != expected):
            raise ValueError("remote restore receipt/live saves mismatch")
        remote_fetch_tree(stage, expected)
        return dict(result, status="DRY_RUN" if dry_run else "PASS")
    taken = {n.split("/")[0].casefold() for n in record["before"]}
    taken.update(t.casefold() for t in TUTORIALS)
    created = {}
    for line in tape.read_text(encoding="utf-8").splitlines():
        event = json.loads(line)
        if (event.get("run_id") == run_id and event.get("event") == "npj_world"
                and event.get("new_world") == 1):
            name = bytes.fromhex(event["directory_hex"]).decode("utf-8")
            remote_save_path(name, device)
            if "/" in name:
                raise ValueError("unsafe world directory")
            key = name.casefold()
            if key in taken or (key in created and created[key] != name):
                raise ValueError("created world collides with a pre-existing world")
            created[key] = name
    tutorial_keys = {t.casefold() for t in TUTORIALS}
    tutorials = {n for n, d in record["before"].items()
                 if "/" not in n and d is None and n.casefold() in tutorial_keys}
    roots = {n for n in current if "/" not in n and
             (n.casefold() in created or n.casefold() in {t.casefold() for t in tutorials})}
    if any(current[n]["sha256"] is not None for n in roots):
        raise ValueError("world became a file")
    if dry_run:
        return dict(status="DRY_RUN", removed=sorted(created.values()), tutorials=sorted(tutorials))
    journal_path = backup / "restore-journal.json"
    plan = dict(run_id=run_id, host=host, device=device, port=port,
                created=sorted(created.values()), tutorials=sorted(tutorials))
    if journal_path.exists():
        saved_plan = json.loads(journal_path.read_text(encoding="utf-8"))
        original = saved_plan.pop("original", None)
        if saved_plan != plan or original is None:
            raise ValueError("remote restore journal/tape mismatch")
    else:
        original = current
        atomic_json(journal_path, dict(plan, original=original))
    validate_remote_tree(original, device)
    # A resume may see original bytes, completed restore bytes, or the one
    # documented empty-directory marker. Never adopt a new live preimage.
    for name, entry in current.items():
        marker = name.endswith("/npj-restore-dir.tmp") and name.rsplit("/", 1)[0] in record["before"]
        marker_entry = dict(sha256=hashlib.sha256(b"NPJ empty directory\n").hexdigest(), bytes=20)
        temporary_owned = False
        if name.endswith(".tmp"):
            target = name[:-4]
            tutorial_target = target.split("/")[0] in tutorials
            payload = None
            if tutorial_target and record["before"].get(target) is not None:
                payload = (backup / "saves" / target).read_bytes()
            elif tutorial_target and target.endswith("/npj-restore-dir.tmp"):
                parent = target.rsplit("/", 1)[0]
                if parent in record["before"] and record["before"][parent] is None:
                    payload = b"NPJ empty directory\n"
            if payload is not None:
                live = remote_read(stage, "fetch", remote_save_path(name, device))
                temporary_owned = live is not None and payload.startswith(live)
        if (entry != original.get(name) and entry != expected.get(name)
                and not (marker and entry == marker_entry) and not temporary_owned):
            raise ValueError("remote restore unowned live bytes: " + name)
    for root in sorted(roots):
        owned = {n: e for n, e in current.items() if n == root or n.startswith(root + "/")}
        for name in sorted(owned, key=lambda n: (n.count("/"), n), reverse=True):
            remote_delete_verified(stage, remote_save_path(name, device),
                                   "dir" if owned[name]["sha256"] is None else "file")
        after_delete = remote_inventory(stage)
        if any(n.casefold() == root.casefold() or n.casefold().startswith(root.casefold()+"/")
               for n in after_delete):
            raise ValueError("remote restore deleted paths still exist: " + root)
    for tutorial in sorted(tutorials):
        entries = {n: d for n, d in record["before"].items()
                   if n == tutorial or n.startswith(tutorial + "/")}
        for name, digest in sorted(entries.items()):
            if digest is not None:
                remote_put_verified(stage, remote_save_path(name, device),
                                    (backup / "saves" / name).read_bytes())
        # PUT creates parent directories. Materialize empty leaf dirs with a
        # temporary file, then explicitly delete it and verify via final listing.
        for name, digest in sorted(entries.items()):
            if digest is None and not any(n.startswith(name+"/") for n in entries):
                marker = name + "/npj-restore-dir.tmp"
                remote_put_verified(stage, remote_save_path(marker, device), b"NPJ empty directory\n")
                remote_delete_verified(stage, remote_save_path(marker, device), "file")
    after = remote_inventory(stage)
    if after != expected:
        raise ValueError("remote saves hash mismatch; unowned changes retained")
    remote_fetch_tree(stage, after)
    if remote_inventory(stage) != expected:
        raise ValueError("remote saves changed during restore verification")
    result = dict(status="PASS", run_id=run_id, removed=sorted(created.values()),
                  hashes=record["before"])
    atomic_json(backup / "restored.json", result)
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("phase", choices=("snapshot", "check", "restore", "corrupt-world",
        "verify-recovery", "stage-migration", "verify-migration", "restore-fixture"))
    p.add_argument("--saves", type=Path)
    p.add_argument("--backup", type=Path, required=True)
    p.add_argument("--run-id", required=True)
    p.add_argument("--tape", type=Path)
    p.add_argument("--card", type=Path)
    p.add_argument("--remote", metavar="WII_HOST",
                   help="journey saves or row 7; stopped game, Stage helper, CW_STAGE_TOKEN environment")
    p.add_argument("--device", choices=("sd", "usb"), default="sd",
                   help="remote Stage storage device (default: sd)")
    p.add_argument("--port", type=int, default=39019, help="remote Stage TCP port (default: 39019)")
    p.add_argument("--world-fixture", type=Path)
    p.add_argument("--slot", default="CavEX Tutorial")
    p.add_argument("--dol-fixture", type=Path)
    p.add_argument("--config-fixture", type=Path)
    p.add_argument("--dry-run", action="store_true")
    a = p.parse_args()
    if not 1 <= a.port <= 65535:
        p.error("--port must be 1..65535")
    if a.remote:
        if a.card or a.saves:
            p.error("--remote is exclusive with --card/--saves")
        if a.phase in ("snapshot", "check", "restore"):
            if a.phase == "restore" and not a.tape:
                p.error("restore --remote requires --tape")
            if a.phase == "snapshot":
                result = remote_snapshot(a.remote, a.backup, a.run_id, a.dry_run, device=a.device, port=a.port)
            elif a.phase == "check":
                remote_check(a.remote, a.backup, a.run_id, device=a.device, port=a.port)
                result = dict(status="PASS")
            else:
                result = remote_restore(a.remote, a.backup, a.run_id, a.tape, a.dry_run,
                                        device=a.device, port=a.port)
            print(json.dumps(result, sort_keys=True))
            return
        if a.phase not in ("corrupt-world", "verify-recovery", "restore-fixture"):
            p.error("--remote does not support migration; requires local --card")
        import new_player_fixtures as f
        if a.phase == "corrupt-world":
            if not a.world_fixture:
                p.error("corrupt-world --remote requires --world-fixture")
            result = f.remote_corrupt_world(a.remote, a.backup, a.run_id,
                                           a.world_fixture, a.slot, a.dry_run, device=a.device, port=a.port)
        elif a.phase == "verify-recovery":
            result = f.remote_verify_recovery(a.remote, a.backup, a.run_id, device=a.device, port=a.port)
        else:
            result = f.remote_restore_fixture(a.remote, a.backup, a.run_id, a.dry_run,
                                              device=a.device, port=a.port)
        print(json.dumps(result, sort_keys=True))
        return
    if a.device != "sd":
        p.error("--device applies only to --remote; local --card/--saves already identifies the drive")
    if a.port != 39019:
        p.error("--port applies only to --remote")
    if a.phase in ("corrupt-world", "verify-recovery", "stage-migration", "verify-migration", "restore-fixture"):
        import new_player_fixtures as f
        if a.phase in ("corrupt-world", "stage-migration") and (not a.card or not a.world_fixture):
            p.error("fixture staging requires --card and --world-fixture")
        if a.phase == "corrupt-world":
            result = f.corrupt_world(a.card, a.backup, a.run_id, a.world_fixture, a.slot, a.dry_run)
        elif a.phase == "stage-migration":
            if not a.dol_fixture or not a.config_fixture:
                p.error("stage-migration requires --dol-fixture and --config-fixture")
            result = f.stage_migration(a.card, a.backup, a.run_id, a.world_fixture,
                                       a.dol_fixture, a.config_fixture, a.dry_run)
        elif a.phase == "restore-fixture":
            result = f.restore_fixture(a.backup, a.run_id, a.dry_run)
        elif a.phase == "verify-recovery":
            result = f.verify_recovery(a.backup, a.run_id)
        else:
            result = f.verify_migration(a.backup, a.run_id)
        print(json.dumps(result, sort_keys=True))
        return
    if a.phase != "check" and not a.saves:
        p.error("snapshot/restore requires --saves")
    if a.phase == "restore" and not a.tape:
        p.error("restore requires --tape")
    if a.phase == "check":
        check(a.backup, a.run_id)
    elif a.phase == "snapshot":
        snapshot(a.saves, a.backup, a.run_id, a.dry_run)
    else:
        restore(a.saves, a.backup, a.run_id, a.tape, a.dry_run)
    print(("DRY_RUN" if a.dry_run else "PASS") + " journey card " + a.phase + ": snapshot hashes verified")


if __name__ == "__main__":
    main()
