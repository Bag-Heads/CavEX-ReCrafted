"""Remote row-7 ownership/failure tests; loopback only, never a console."""
from contextlib import redirect_stderr
import io
import json
import shutil
import socket
import subprocess
from pathlib import Path
import struct
import sys
import threading
import time
from tempfile import TemporaryDirectory
import unittest
from unittest import mock
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import new_player_fixtures as f
import new_player_card as card
from test_new_player_fixtures import world_fixture


class FakeStage:
    def __init__(self, device="sd"):
        self.device = device
        self.saves_root = device + ":/apps/cavex-recrafted/saves"
        self.files = {self.saves_root + "/keeper/level.dat": b"keep"}
        self.dirs = {self.saves_root, self.saves_root + "/keeper"}
        self.calls = []
        self.fail = None
        self.sticky = None
        self.reset_once = None

    def call(self, op, path):
        self.calls.append((op, path))
        if self.fail == (op, path):
            raise OSError("injected transport failure")

    def worlds(self):
        self.call("list", self.saves_root)
        return {p[len(self.saves_root)+1:].split("/")[0]
                for p in self.dirs | self.files.keys() if p.startswith(self.saves_root + "/")}

    def fetch(self, path):
        self.call("fetch", path)
        return self.files.get(path)

    def hashes(self, slot):
        base = self.saves_root + "/" + slot + "/"
        self.call("hash", base)
        return {p[len(base):]: f.sha(b) for p, b in self.files.items()
                if p.startswith(base)}

    def saves_tree(self):
        self.call("tree", self.saves_root)
        base = self.saves_root + "/"
        return {p[len(base):]: dict(sha256=f.sha(self.files[p]) if p in self.files else None,
                                  bytes=len(self.files[p]) if p in self.files else 0)
                for p in self.dirs | self.files.keys() if p.startswith(base)}

    def put(self, path, data):
        self.call("put", path)
        self.files[path] = data
        self.files.pop(path + ".tmp", None)  # Stage renames its completed scratch file.
        parent = path.rsplit("/", 1)[0]
        while parent.startswith(self.saves_root + "/"):
            self.dirs.add(parent)
            parent = parent.rsplit("/", 1)[0]
        if self.reset_once == ("put", path):
            self.reset_once = None
            raise ConnectionResetError("reply lost after PUT")

    def delete(self, path, mode):
        self.call("delete-" + mode, path)
        if path == self.sticky:
            return
        if mode == "file":
            self.files.pop(path, None)
        else:
            if any(p.startswith(path + "/") for p in self.dirs | self.files.keys()):
                raise ValueError("not_empty")
            self.dirs.discard(path)
        if self.reset_once == ("delete-" + mode, path):
            self.reset_once = None
            raise ConnectionResetError("reply lost after DELETE")


class RemoteFixtureTest(unittest.TestCase):
    def setUp(self):
        pause = mock.patch.object(f.time, "sleep")
        pause.start()
        self.addCleanup(pause.stop)
        self.tmp = TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.fixture = world_fixture(self.root / "fixture")
        self.backup = self.root / "backup"
        self.stage = FakeStage()
        self.world = f.REMOTE_SAVES + "/CavEX Tutorial"

    def stage_world(self, dry_run=False):
        return f.remote_corrupt_world("fake", self.backup, "r7", self.fixture,
                                      dry_run=dry_run, transport=self.stage)

    def recover(self, changed_header=False):
        r = json.loads((self.backup / "fixture.json").read_text())
        w = r["witness"]
        raw = bytearray(self.stage.files[self.world + "/region/" + w["region"]])
        if changed_header:
            raw[4096:4100] = (123456).to_bytes(4, "big")
        damaged = raw[w["sector"]*4096:(w["sector"]+w["sectors"])*4096]
        base = self.world + "/" + f.quarantine_paths(w)[0]
        self.stage.put(base, bytes(damaged))
        self.stage.put(base + ".header", bytes(raw[:8192]))
        self.stage.put(base + ".meta", ("CWQUARANTINE1\n"
            f"dimension=0\nx={w['chunk'][0]}\nz={w['chunk'][1]}\n"
            f"source_offset={w['sector']}\nsource_count={w['sectors']}\n"
            f"physical_bytes={len(raw)}\nbyte_count={len(damaged)}\nmissing_bytes=0\n"
            f"crc32={zlib.crc32(damaged):08x}\nheader_crc32={zlib.crc32(raw[:8192]):08x}\n"
            "reason=length\n").encode())
        def tag(kind, name, data):
            return bytes([kind])+struct.pack(">H", len(name))+name.encode()+data
        level = b"".join(tag(7, name, struct.pack(">i", size)+b"\0"*size)
            for name, size in (("Blocks",32768),("Data",16384),("SkyLight",16384),
                               ("BlockLight",16384),("HeightMap",256)))
        level += tag(3,"xPos",struct.pack(">i", w["chunk"][0]))
        level += tag(3,"zPos",struct.pack(">i", w["chunk"][1]))+b"\0"
        encoded = zlib.compress(tag(10,"",tag(10,"Level",level)+b"\0"))
        start = w["sector"]*4096
        raw[start:start+5+len(encoded)] = struct.pack(">I", len(encoded)+1) + b"\x02" + encoded
        self.stage.put(self.world + "/region/" + w["region"], bytes(raw))
        # Model the ordinary save rotation, which must already be tool-owned.
        self.assertIn(self.world + "/level.dat_old", r["created_files"])
        self.stage.files[self.world + "/level.dat_old"] = self.stage.files[self.world + "/level.dat"]
        for name in ("chests.dat", "signs.dat"):
            for target in (name, name+"_old"):
                self.assertIn(self.world+"/"+target, r["created_files"])
            self.stage.files[self.world+"/"+name+"_old"] = self.stage.files[self.world+"/"+name]
        return base

    def restore(self):
        return f.remote_restore_fixture("fake", self.backup, "r7", transport=self.stage)

    def test_stage_recover_restore_owned_paths_and_fetch_gone(self):
        before = dict(self.stage.files)
        self.assertEqual(self.stage_world(True)["status"], "DRY_RUN")
        self.assertFalse(self.backup.exists())
        self.assertEqual(self.stage.files, before)
        self.stage_world()
        record = json.loads((self.backup / "fixture.json").read_text())
        self.assertEqual(set(record["created_files"]), set(self.stage.files)-set(before))
        base = self.recover()
        self.assertEqual(f.remote_verify_recovery("fake", self.backup, "r7",
                         transport=self.stage)["status"], "PASS")
        self.assertEqual(self.restore()["status"], "PASS")
        self.assertEqual(self.stage.files, before)
        deleted = [p for op, p in self.stage.calls if op == "delete-file"]
        self.assertEqual(set(deleted), set(record["created_files"]) |
                         {base, base+".header", base+".meta"})
        self.assertIn(("tree", f.REMOTE_SAVES), self.stage.calls)
        self.assertFalse(any(op == "delete-tree" for op, _ in self.stage.calls))
        self.assertFalse(any(p == f.REMOTE_SAVES for op, p in self.stage.calls if op.startswith("delete")))

    def test_recovery_region_journals_created_after_staging_restore(self):
        # B9 failed on this neighbouring region, not the corrupted region.
        region = self.fixture / "region/r.0.-1.mcr"
        region.write_bytes((self.fixture / "region/r.-1.0.mcr").read_bytes())
        before = dict(self.stage.files)
        self.stage_world()
        self.recover()
        record = json.loads((self.backup / "fixture.json").read_text())
        # v3 empty journal: region_journal_fill_head/open_impl writes 20 bytes.
        journal = b"CWIDX003" + struct.pack(">II", 0, 0xffffffff) + b"\0"*4
        paths = [self.world + "/region/" + name + suffix
                 for name in ("r.-1.0.mcr", "r.0.-1.mcr")
                 for suffix in (".idx", ".idx_new")]
        for path in paths:
            self.assertNotIn(path, record["created_files"])
            self.stage.put(path, journal)
        self.assertEqual(f.remote_verify_recovery("fake", self.backup, "r7",
                         transport=self.stage)["status"], "PASS")
        calls = len(self.stage.calls)
        dry = f.remote_restore_fixture("fake", self.backup, "r7", dry_run=True,
                                       transport=self.stage)
        self.assertTrue(set(paths) <= set(dry["delete"]))
        self.assertFalse(any(op.startswith("delete") for op, _ in self.stage.calls[calls:]))
        self.assertFalse((self.backup / "fixture-restored.json").exists())
        self.stage.reset_once = ("delete-file", paths[0])
        self.assertEqual(self.restore()["status"], "PASS")
        self.assertEqual(self.stage.files, before)
        self.assertFalse(any(p.startswith(self.world) for p in self.stage.dirs))
        for path in paths:
            self.assertIn(("delete-file", path), self.stage.calls)
        self.assertEqual(self.restore()["status"], "PASS")

    def test_region_journal_ownership_is_exact_and_completed_only(self):
        self.stage_world()
        for relative in ("region/r.99.99.mcr.idx", "region/r.-1.0.mcr.idx.bak",
                         "region/r.-1.0.mcr.idx_new.tmp", "level.dat.idx",
                         "DIM-1/region/r.-1.0.mcr.idx"):
            with self.subTest(relative=relative):
                path = self.world + "/" + relative
                # A known journal beside an unknown file cannot bypass admission.
                known = self.world + "/region/r.-1.0.mcr.idx"
                dirs = set(self.stage.dirs)
                self.stage.put(known, b"CWIDX003")
                self.stage.put(path, b"foreign bytes")
                before = dict(self.stage.files)
                calls = len(self.stage.calls)
                with self.assertRaisesRegex(ValueError, "unowned"):
                    self.restore()
                self.assertEqual(self.stage.files, before)
                self.assertFalse(any(op.startswith("delete") for op, _ in self.stage.calls[calls:]))
                self.assertFalse((self.backup / "fixture-restored.json").exists())
                del self.stage.files[path]
                del self.stage.files[known]
                self.stage.dirs = dirs
        record_path = self.backup / "fixture.json"
        record = json.loads(record_path.read_text())
        record["complete"] = False
        record_path.write_text(json.dumps(record))
        path = self.world + "/region/r.-1.0.mcr.idx"
        self.stage.files[path] = b"CWIDX003"
        calls = len(self.stage.calls)
        with self.assertRaisesRegex(ValueError, "unowned"):
            self.restore()
        self.assertFalse(any(op.startswith("delete") for op, _ in self.stage.calls[calls:]))
        self.assertEqual(self.stage.files[path], b"CWIDX003")

    def test_each_fixture_mutation_accepts_lost_reply_and_resumes(self):
        self.stage_world()
        staged = dict(self.stage.files)
        record = json.loads((self.backup / "fixture.json").read_text())
        self.restore()
        deletes = [(op, path) for op, path in self.stage.calls if op.startswith("delete")]
        for op, path in deletes:
            with self.subTest(op=op, path=path):
                self.stage.files = dict(staged)
                self.stage.dirs = {f.REMOTE_SAVES, f.REMOTE_SAVES + "/keeper"}
                for p in staged:
                    parent = p.rsplit("/", 1)[0]
                    while parent.startswith(f.REMOTE_SAVES + "/"):
                        self.stage.dirs.add(parent)
                        parent = parent.rsplit("/", 1)[0]
                if path not in (self.stage.files if op == "delete-file" else self.stage.dirs):
                    continue
                (self.backup / "fixture-restored.json").unlink()
                self.stage.reset_once = (op, path)
                self.assertEqual(self.restore()["status"], "PASS")
                self.assertIsNone(self.stage.reset_once)
                self.assertEqual(self.stage.files, {f.REMOTE_SAVES + "/keeper/level.dat": b"keep"})
        self.assertEqual(record["complete"], True)

    def test_partial_fixture_stage_reruns_with_existing_backup(self):
        target = self.world + "/region/r.-1.0.mcr"
        self.stage.fail = ("put", target)
        with self.assertRaises(OSError): self.stage_world()
        self.assertTrue(self.backup.exists())
        self.stage.fail = None
        self.stage.reset_once = ("put", target)
        self.assertEqual(self.stage_world()["status"], "PASS")
        self.assertIsNone(self.stage.reset_once)
        self.assertEqual(self.restore()["status"], "PASS")

    def test_refuse_existing_world_even_empty_or_case_variant(self):
        for name in ("CavEX Tutorial", "cavex tutorial"):
            with self.subTest(name=name):
                self.stage.dirs.add(f.REMOTE_SAVES + "/" + name)
                with self.assertRaisesRegex(ValueError, "exists"):
                    self.stage_world()
                self.assertFalse(self.backup.exists())
                self.assertFalse(any(op == "put" for op, _ in self.stage.calls))

    def test_transport_failure_stops_and_partial_stage_restores(self):
        self.stage.fail = ("list", f.REMOTE_SAVES)
        with self.assertRaises(OSError): self.stage_world()
        self.assertFalse(self.backup.exists())
        self.stage.fail = ("put", self.world + "/region/r.-1.0.mcr")
        with self.assertRaises(OSError): self.stage_world()
        record = json.loads((self.backup / "fixture.json").read_text())
        self.assertIn(self.stage.fail[1], record["created_files"])
        self.assertNotIn(self.world + "/npj-damaged.bin", record["created_files"])
        self.stage.fail = None
        self.restore()
        self.assertEqual(self.stage.files, {f.REMOTE_SAVES + "/keeper/level.dat": b"keep"})

    def test_bad_quarantine_or_unrecovered_region_refused(self):
        self.stage_world()
        with self.assertRaises(ValueError):
            f.remote_verify_recovery("fake", self.backup, "r7", transport=self.stage)
        base = self.recover()
        self.stage.files[base] = b"wrong"
        with self.assertRaisesRegex(ValueError, "quarantine"):
            f.remote_verify_recovery("fake", self.backup, "r7", transport=self.stage)

    def test_live_quarantine_header_can_include_other_saved_timestamps(self):
        self.stage_world()
        self.recover(changed_header=True)
        self.assertEqual(f.remote_verify_recovery("fake", self.backup, "r7",
                         transport=self.stage)["status"], "PASS")

    def test_restore_does_not_accept_sticky_delete_or_tree_error(self):
        self.stage_world()
        path = self.world + "/level.dat"
        self.stage.fail = ("tree", f.REMOTE_SAVES)
        with self.assertRaises(OSError): self.restore()
        self.assertFalse((self.backup / "fixture-restored.json").exists())
        self.stage.fail = None
        # Recreate after the interrupted delete, simulating a lying transport.
        self.stage.files[path] = b"still present"
        self.stage.sticky = path
        with self.assertRaisesRegex(ValueError, "still exists"): self.restore()
        self.assertFalse((self.backup / "fixture-restored.json").exists())

    def test_unknown_file_preserved_and_restore_not_marked_pass(self):
        self.stage_world()
        other = self.world + "/unowned.txt"
        self.stage.files[other] = b"keep"
        with self.assertRaisesRegex(ValueError, "unowned"): self.restore()
        self.assertEqual(self.stage.files[other], b"keep")
        self.assertNotIn(("delete-file", other), self.stage.calls)
        self.assertFalse((self.backup / "fixture-restored.json").exists())

    def test_manifest_tampering_and_wrong_host_run_refused_before_transport(self):
        self.stage_world()
        for host, run in (("other", "r7"), ("fake", "wrong")):
            with self.assertRaises(ValueError):
                f.remote_restore_fixture(host, self.backup, run, transport=self.stage)
        record_path = self.backup / "fixture.json"
        r = json.loads(record_path.read_text())
        r["created_files"].append("sd:/apps/cavex-recrafted/boot.dol")
        record_path.write_text(json.dumps(r))
        calls = len(self.stage.calls)
        with self.assertRaises(ValueError): self.restore()
        self.assertEqual(len(self.stage.calls), calls)

    def test_every_recovery_fetch_and_delete_error_stops(self):
        self.stage_world()
        base = self.recover()
        for op, path in [("fetch", base), ("fetch", base+".header"),
                         ("fetch", base+".meta"), ("hash", self.world+"/"),
                         ("fetch", self.world+"/region/r.-1.0.mcr")]:
            with self.subTest(op=op, path=path):
                self.stage.fail = (op, path)
                with self.assertRaises(OSError):
                    f.remote_verify_recovery("fake", self.backup, "r7", transport=self.stage)
                self.assertEqual(self.stage.calls[-1], (op, path))
        self.stage.fail = ("delete-file", self.world+"/level.dat")
        with self.assertRaises(OSError): self.restore()
        self.assertEqual(self.stage.calls[-1], self.stage.fail)
        self.assertFalse((self.backup/"fixture-restored.json").exists())

    def test_extra_quarantine_refused_and_preserved(self):
        self.stage_world()
        self.recover()
        extra = self.world+"/quarantine/DIM0/c.-1.0.1.bin"
        self.stage.put(extra, b"extra")
        with self.assertRaisesRegex(ValueError, "exactly one"):
            f.remote_verify_recovery("fake", self.backup, "r7", transport=self.stage)
        with self.assertRaisesRegex(ValueError, "unowned"): self.restore()
        self.assertEqual(self.stage.files[extra], b"extra")

    def test_staging_readback_error_retains_owned_temporary_path_for_restore(self):
        self.stage.fail = ("fetch", self.world+"/level.dat")
        with self.assertRaises(OSError): self.stage_world()
        record = json.loads((self.backup/"fixture.json").read_text())
        self.assertFalse(record["complete"])
        self.assertEqual(record["created_files"], [self.world+"/level.dat"])
        scratch = self.world+"/level.dat.tmp"
        self.stage.put(scratch, (self.fixture / "level.dat").read_bytes()[:5])
        self.stage.fail = None
        self.restore()
        self.assertNotIn(scratch, self.stage.files)

    def test_checkpoint_archive_initial_images_and_existing_fallback(self):
        files = f.remote_checkpoint_files(self.fixture)
        self.assertEqual(files["chests.dat"], b"\x01"+b"\xff"*(256*12)+b"\0"*(256*54*6))
        self.assertEqual(files["signs.dat"], b"\0"+b"\xff"*(256*12)+b" "*(256*64))
        self.assertEqual(files["chests.dat_old"], files["chests.dat"])
        (self.fixture/"signs.dat_old").write_bytes(b"existing fallback")
        files = f.remote_checkpoint_files(self.fixture)
        self.assertEqual(files["signs.dat"], b"existing fallback")
        self.assertNotIn("signs.dat_old", files)

    def test_invalid_metadata_and_compressed_non_nbt_refused(self):
        self.stage_world()
        base = self.recover()
        meta = self.stage.files[base+".meta"]
        self.stage.files[base+".meta"] = b"CWQUARANTINE1\n"
        with self.assertRaisesRegex(ValueError, "metadata"):
            f.remote_verify_recovery("fake", self.backup, "r7", transport=self.stage)
        self.stage.files[base+".meta"] = meta
        region = self.world+"/region/r.-1.0.mcr"
        raw = bytearray(self.stage.files[region])
        encoded = zlib.compress(b"compressed but not NBT")
        raw[8192:8197+len(encoded)] = struct.pack(">I",len(encoded)+1)+b"\x02"+encoded
        self.stage.files[region] = bytes(raw)
        with self.assertRaises(ValueError):
            f.remote_verify_recovery("fake", self.backup, "r7", transport=self.stage)

    def test_remote_migration_and_mixed_local_remote_cli_refused_before_connect(self):
        tool = Path(f.__file__).with_name("new_player_card.py")
        import subprocess
        for phase, extra in (("stage-migration", []), ("verify-migration", []),
                             ("corrupt-world", ["--card",str(self.root)])):
            with self.subTest(phase=phase):
                result = subprocess.run([sys.executable,str(tool),phase,"--remote","fake",
                    "--backup",str(self.backup),"--run-id","r7",*extra],capture_output=True,text=True)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertIn("--remote", result.stderr)


class RemoteJourneyTest(unittest.TestCase):
    def setUp(self):
        pause = mock.patch.object(f.time, "sleep")
        pause.start()
        self.addCleanup(pause.stop)
        self.tmp = TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.backup = self.root / "backup"
        self.tape = self.root / "tape.ndjson"
        self.tape.write_text("")
        self.stage = FakeStage()
        self.tutorial = f.REMOTE_SAVES + "/cAvEx Tutorial"
        self.stage.put(self.tutorial + "/level.dat", b"tutorial\x00\xff")
        self.stage.put(self.tutorial + "/other/.hidden", b"")
        self.stage.dirs.add(self.tutorial + "/empty")

    def snapshot(self, **kwargs):
        return card.remote_snapshot("fake", self.backup, "r3", transport=self.stage, **kwargs)

    def restore(self, **kwargs):
        return card.remote_restore("fake", self.backup, "r3", self.tape,
                                   transport=self.stage, **kwargs)

    def created(self, name, run="r3", new=1):
        with self.tape.open("a") as out:
            out.write(json.dumps(dict(event="npj_world", run_id=run, new_world=new,
                                      directory_hex=name.encode().hex())) + "\n")

    def test_roundtrip_tutorial_bytes_empty_files_dirs_and_only_tape_world(self):
        before = self.stage.saves_tree()
        self.snapshot()
        self.assertEqual(card.remote_check("fake", self.backup, "r3")["before"],
                         {p: e["sha256"] for p, e in before.items()})
        self.stage.put(self.tutorial + "/level.dat", b"changed")
        self.stage.put(self.tutorial + "/extra", b"extra")
        self.stage.put(f.REMOTE_SAVES + "/new world/region/a", b"created")
        self.created("new world")
        self.restore()
        self.assertEqual(self.stage.saves_tree(), before)
        self.assertTrue((self.backup / "restored.json").exists())
        deletes = [p for op, p in self.stage.calls if op.startswith("delete")]
        self.assertFalse(any("/keeper" in p or p == f.REMOTE_SAVES for p in deletes))
        self.assertFalse(any(op == "delete-tree" for op, _ in self.stage.calls))
        with self.assertRaises(ValueError): card.remote_check("fake", self.backup, "r3")

    def test_restore_first_delete_reset_and_rerun_journal(self):
        before = self.stage.saves_tree()
        self.snapshot()
        created = f.REMOTE_SAVES + "/new world"
        self.stage.put(created + "/a", b"created")
        self.created("new world")
        self.stage.reset_once = ("delete-file", created + "/a")
        self.assertEqual(self.restore()["status"], "PASS")
        self.assertEqual(self.stage.saves_tree(), before)
        self.assertTrue((self.backup / "restore-journal.json").exists())

    def test_each_journey_mutation_lost_reply(self):
        # Build each scenario afresh so a previous restore cannot hide a step.
        def scenario(root):
            backup = root / "backup"
            tape = root / "tape.ndjson"
            tape.write_text(json.dumps(dict(event="npj_world", run_id="r3", new_world=1,
                                             directory_hex=b"new world".hex())) + "\n")
            stage = FakeStage()
            tutorial = f.REMOTE_SAVES + "/CavEX Tutorial"
            stage.put(tutorial + "/level.dat", b"original")
            stage.dirs.add(tutorial + "/empty")
            card.remote_snapshot("fake", backup, "r3", transport=stage)
            stage.put(tutorial + "/level.dat", b"changed")
            stage.put(f.REMOTE_SAVES + "/new world/a", b"created")
            return backup, tape, stage
        with TemporaryDirectory() as tmp:
            backup, tape, stage = scenario(Path(tmp))
            stage.calls.clear()
            card.remote_restore("fake", backup, "r3", tape, transport=stage)
            mutations = [(op, path) for op, path in stage.calls
                         if op in ("put", "delete-file", "delete-dir")]
        for op, path in mutations:
            with self.subTest(op=op, path=path), TemporaryDirectory() as tmp:
                backup, tape, stage = scenario(Path(tmp))
                expected = json.loads((backup / "manifest.json").read_text())["before"]
                stage.reset_once = (op, path)
                card.remote_restore("fake", backup, "r3", tape, transport=stage)
                self.assertIsNone(stage.reset_once)
                self.assertEqual({n:e["sha256"] for n,e in stage.saves_tree().items()}, expected)

    def test_unowned_extra_missing_or_changed_refuses_pass(self):
        for mode in ("extra", "missing", "changed"):
            with self.subTest(mode=mode), TemporaryDirectory() as tmp:
                self.backup = Path(tmp) / "backup"
                self.stage = FakeStage()
                self.snapshot()
                keeper = f.REMOTE_SAVES + "/keeper/level.dat"
                if mode == "extra":
                    self.stage.put(f.REMOTE_SAVES + "/not-owned/a", b"retain")
                    self.created("not-owned", "other")
                    self.created("not-owned", new=0)
                elif mode == "missing": del self.stage.files[keeper]
                else: self.stage.files[keeper] = b"different"
                with self.assertRaises(ValueError): self.restore()
                self.assertFalse((self.backup / "restored.json").exists())
                self.assertFalse(any(op.startswith("delete") for op, _ in self.stage.calls))

    def test_snapshot_failure_corruption_instability_and_limits(self):
        for mode in ("tree", "fetch", "unstable", "hash", "size", "total", "count"):
            with self.subTest(mode=mode), TemporaryDirectory() as tmp:
                self.backup = Path(tmp) / "backup"
                self.stage = FakeStage()
                original = self.stage.saves_tree
                def listing():
                    result = original()
                    if mode == "unstable" and self.backup.exists(): result["late"] = dict(sha256=None, bytes=0)
                    if mode == "hash": result["keeper/level.dat"]["sha256"] = "0"*64
                    if mode == "size": result["keeper/level.dat"]["bytes"] = 8*1024*1024
                    if mode == "total": result.update({f"keeper/file{i}":dict(sha256="0"*64, bytes=8*1024*1024-1) for i in range(33)})
                    if mode == "count": result.update({f"dir{i}":dict(sha256=None, bytes=0) for i in range(4097)})
                    return result
                self.stage.saves_tree = listing
                if mode == "tree": self.stage.fail = ("tree", f.REMOTE_SAVES)
                if mode == "fetch": self.stage.fail = ("fetch", f.REMOTE_SAVES + "/keeper/level.dat")
                with self.assertRaises((OSError, ValueError)): self.snapshot()
                self.assertFalse((self.backup / "manifest.json").exists())
                if mode in ("size", "total", "count"):
                    self.assertFalse(any(op == "fetch" for op, _ in self.stage.calls))

    def test_changed_listing_after_tutorial_put_or_final_fetch_refuses(self):
        for timing, change in (("put", "extra"), ("put", "missing"),
                               ("fetch", "extra"), ("fetch", "missing")):
            with self.subTest(timing=timing, change=change), TemporaryDirectory() as tmp:
                self.backup = Path(tmp) / "backup"
                self.stage = FakeStage()
                tutorial = f.REMOTE_SAVES + "/CavEX Tutorial/level.dat"
                self.stage.put(tutorial, b"original")
                self.snapshot()
                action = getattr(self.stage, timing)
                keeper = f.REMOTE_SAVES + "/keeper/level.dat"
                def mutate(path, *args):
                    result = action(path, *args)
                    if path == (tutorial if timing == "put" else keeper):
                        if change == "extra":
                            self.stage.files[f.REMOTE_SAVES + "/keeper/extra"] = b"unexpected"
                        else:
                            self.stage.files.pop(keeper, None)
                    return result
                with mock.patch.object(self.stage, timing, side_effect=mutate):
                    with self.assertRaises(ValueError): self.restore()
                self.assertFalse((self.backup / "restored.json").exists())
                if change == "extra":
                    self.assertIn(f.REMOTE_SAVES + "/keeper/extra", self.stage.files)

    def test_empty_saves_and_dry_run_are_reversible(self):
        self.stage.files.clear()
        self.stage.dirs = {f.REMOTE_SAVES}
        self.assertEqual(self.snapshot(dry_run=True)["status"], "DRY_RUN")
        self.assertFalse(self.backup.exists())
        self.snapshot()
        self.stage.put(f.REMOTE_SAVES + "/new/a", b"new")
        self.created("new")
        self.restore(dry_run=True)
        self.assertFalse((self.backup / "restored.json").exists())
        self.assertIn(f.REMOTE_SAVES + "/new/a", self.stage.files)
        self.restore()
        self.assertEqual(self.stage.saves_tree(), {})

    def test_restore_transport_errors_and_sticky_deletion_never_receipt(self):
        for op in ("tree", "delete-file", "delete-dir", "put", "fetch", "sticky"):
            with self.subTest(op=op), TemporaryDirectory() as tmp:
                self.backup = Path(tmp) / "backup"
                self.stage = FakeStage()
                tutorial = f.REMOTE_SAVES + "/CavEX Tutorial"
                self.stage.put(tutorial + "/level.dat", b"original")
                self.snapshot()
                created = f.REMOTE_SAVES + "/new world"
                self.stage.put(created + "/a", b"new")
                self.created("new world")
                paths = {"tree":f.REMOTE_SAVES, "delete-file":created+"/a",
                         "delete-dir":created, "put":tutorial+"/level.dat",
                         "fetch":tutorial+"/level.dat"}
                if op == "sticky": self.stage.sticky = created+"/a"
                else: self.stage.fail = (op, paths[op])
                with self.assertRaises((OSError, ValueError)): self.restore()
                self.assertFalse((self.backup / "restored.json").exists())

    def test_casefold_collision_wrong_host_tape_and_backup_refused(self):
        self.snapshot()
        with self.assertRaises(ValueError): card.check(self.backup, "r3")
        with self.assertRaises(ValueError): card.remote_check("other", self.backup, "r3")
        self.created("KEEPER")
        with self.assertRaisesRegex(ValueError, "collid"): self.restore()
        self.assertFalse(any(op.startswith("delete") for op, _ in self.stage.calls))
        (self.backup / "saves/keeper/level.dat").write_bytes(b"corrupted")
        with self.assertRaises(ValueError): card.remote_check("fake", self.backup, "r3")
        self.backup = self.root / "collision"
        self.stage.dirs.add(f.REMOTE_SAVES + "/KEEPER")
        with self.assertRaisesRegex(ValueError, "casefold"): self.snapshot()

    def test_cli_remote_dispatch_and_tape_required(self):
        for phase in ("snapshot", "check", "restore"):
            args = ["new_player_card.py", phase, "--remote", "fake", "--backup",
                    str(self.backup), "--run-id", "r3", "--tape", str(self.tape)]
            name = "remote_" + phase
            with mock.patch.object(sys, "argv", args), mock.patch.object(card, name, return_value={}) as action:
                card.main()
                action.assert_called_once()
        with mock.patch.object(sys, "argv", args[:-2]):
            with self.assertRaises(SystemExit): card.main()

    @unittest.skipUnless(shutil.which("powershell") or shutil.which("pwsh"), "PowerShell not installed")
    def test_runner_remote_switch_forwarding_without_network(self):
        repo = Path(__file__).resolve().parents[1]
        shell = shutil.which("powershell") or shutil.which("pwsh")
        stub = self.root / "stub.ps1"
        log = self.root / "args.json"
        stub.write_text("$args | ConvertTo-Json | Set-Content -LiteralPath '" +
                        str(log).replace("'", "''") + "'; $global:LASTEXITCODE=0")
        for runner in ("run_staged_wii_hardware.ps1", "run_wii_hardware.ps1"):
            for step in ("snapshot", "restore"):
                args = [shell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                        str(repo / "tools" / runner), "-WiiHost", "fake.invalid",
                        "-Profile", "new_player_journey", "-RunId", "remote_stub",
                        "-OutRoot", str(self.root / "out"), "-Python", str(stub),
                        "-RemoteSaves", "-JourneyCardStep", step]
                result = subprocess.run(args, capture_output=True, text=True, timeout=30)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                forwarded = json.loads(log.read_text(encoding="utf-8-sig"))
                self.assertEqual(forwarded[1], step)
                self.assertEqual(forwarded[forwarded.index("--remote")+1], "fake.invalid")
                self.assertNotIn("--saves", forwarded)
                self.assertEqual("--tape" in forwarded, step == "restore")
        helper = repo / "tools/new_player_card_step.ps1"
        code = (f". '{helper}'; Invoke-NpjCardStep -Step run -Profile new_player_journey "
                f"-WiiHost fake.invalid -RemoteSaves -OutRoot '{self.root}' "
                f"-RunId r3 -Python '{stub}'")
        result = subprocess.run([shell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", code],
                                capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        forwarded = json.loads(log.read_text(encoding="utf-8-sig"))
        self.assertEqual(forwarded[1], "check")
        self.assertIn("--remote", forwarded)


class UsbJourneyTest(unittest.TestCase):
    def test_usb_snapshot_restores_only_usb_and_binds_device(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            backup, tape = root / "backup", root / "tape.jsonl"
            stage = FakeStage("usb")
            saves = stage.saves_root
            stage.put(saves + "/CavEX Tutorial/empty", b"")
            stage.dirs.add(saves + "/CavEX Tutorial/empty-dir")
            before = dict(stage.files)
            card.remote_snapshot("fake", backup, "usb-run", transport=stage, device="usb")
            manifest = card.remote_check("fake", backup, "usb-run", device="usb")
            self.assertEqual(manifest["device"], "usb")
            self.assertEqual(manifest["saves"], saves)
            for device in ("sd",):
                with self.assertRaises(ValueError):
                    card.remote_check("fake", backup, "usb-run", device=device)
                calls = list(stage.calls)
                with self.assertRaises(ValueError):
                    card.remote_restore("fake", backup, "usb-run", tape,
                                        transport=stage, device=device)
                self.assertEqual(stage.calls, calls)
            stage.put(saves + "/CavEX Tutorial/empty", b"changed")
            stage.put(saves + "/created/region/a", b"new")
            tape.write_text(json.dumps(dict(run_id="usb-run", event="npj_world", new_world=1,
                                           directory_hex=b"created".hex())) + "\n")
            card.remote_restore("fake", backup, "usb-run", tape, transport=stage, device="usb")
            self.assertEqual(stage.files, before)
            self.assertIn(saves + "/CavEX Tutorial/empty-dir", stage.dirs)
            self.assertTrue(all(path.startswith("usb:") for _, path in stage.calls))

    def test_bound_transport_mismatch_and_cli_device(self):
        with TemporaryDirectory() as tmp:
            backup = Path(tmp) / "backup"
            stage = FakeStage("sd")
            with self.assertRaises(ValueError):
                card.remote_snapshot("fake", backup, "r", transport=stage, device="usb")
            self.assertFalse(stage.calls)
            for phase in ("snapshot", "check", "restore"):
                args = ["new_player_card.py", phase, "--remote", "fake", "--device", "usb",
                        "--backup", str(backup), "--run-id", "r", "--tape", str(Path(tmp)/"tape")]
                with mock.patch.object(sys, "argv", args), mock.patch.object(
                        card, "remote_" + phase, return_value={}) as action:
                    card.main()
                    self.assertEqual(action.call_args.kwargs["device"], "usb")

    def test_usb_fixture_roundtrip_owns_only_usb_paths(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            fixture = world_fixture(root / "fixture")
            backup = root / "backup"
            stage = FakeStage("usb")
            before = dict(stage.files)
            f.remote_corrupt_world("fake", backup, "usb-fixture", fixture,
                                   transport=stage, device="usb")
            with self.assertRaises(ValueError):
                f.remote_restore_fixture("fake", backup, "usb-fixture", transport=stage)
            journals = [stage.saves_root + "/CavEX Tutorial/region/r.-1.0.mcr" + suffix
                        for suffix in (".idx", ".idx_new")]
            for path in journals:
                stage.put(path, b"CWIDX003" + struct.pack(">II", 0, 0xffffffff) + b"\0"*4)
            f.remote_restore_fixture("fake", backup, "usb-fixture", transport=stage, device="usb")
            for path in journals:
                self.assertIn(("delete-file", path), stage.calls)
            self.assertEqual(stage.files, before)
            self.assertTrue(all(path.startswith("usb:") for _, path in stage.calls))

    def test_custom_port_snapshot_and_cli_bind_endpoint(self):
        with TemporaryDirectory() as tmp:
            backup, tape = Path(tmp)/"backup", Path(tmp)/"tape"
            tape.write_text("")
            stage = FakeStage("usb")
            stage.port = 40001
            card.remote_snapshot("fake", backup, "r", transport=stage, device="usb", port=40001)
            self.assertEqual(card.remote_check("fake", backup, "r", device="usb", port=40001)["port"],
                             40001)
            with self.assertRaises(ValueError):
                card.remote_check("fake", backup, "r", device="usb")
            calls = list(stage.calls)
            with self.assertRaises(ValueError):
                card.remote_restore("fake", backup, "r", tape, transport=stage, device="usb")
            self.assertEqual(stage.calls, calls)
            for phase in ("snapshot", "check", "restore"):
                args = ["new_player_card.py", phase, "--remote", "fake", "--device", "usb",
                        "--port", "40001", "--backup", str(backup), "--run-id", "r", "--tape", str(tape)]
                with mock.patch.object(sys, "argv", args), mock.patch.object(
                        card, "remote_" + phase, return_value={}) as action:
                    card.main()
                    self.assertEqual(action.call_args.kwargs["port"], 40001)


class ResetRecoveryTest(unittest.TestCase):
    def setUp(self):
        pause = mock.patch.object(f.time, "sleep")
        pause.start()
        self.addCleanup(pause.stop)
        network = mock.patch.object(f.socket, "create_connection", side_effect=AssertionError("network forbidden"))
        network.start()
        self.addCleanup(network.stop)

    def scenario(self, root, phase):
        stage, backup = FakeStage(), root / "backup"
        original = stage.saves_tree()
        if phase.startswith("fixture"):
            fixture = world_fixture(root / "fixture")
            staging = lambda: f.remote_corrupt_world("fake", backup, "r", fixture, transport=stage)
            restore = lambda: f.remote_restore_fixture("fake", backup, "r", transport=stage)
            action = staging
            if phase == "fixture-restore":
                staging()
                action = restore
        else:
            tutorial = stage.saves_root + "/CavEX Tutorial"
            stage.put(tutorial + "/level.dat", b"original")
            stage.dirs.add(tutorial + "/empty")
            original = stage.saves_tree()
            card.remote_snapshot("fake", backup, "r", transport=stage)
            stage.put(tutorial + "/level.dat", b"changed")
            stage.put(stage.saves_root + "/new/a", b"created")
            tape = root / "tape"
            tape.write_text(json.dumps(dict(event="npj_world", run_id="r", new_world=1,
                                             directory_hex=b"new".hex())) + chr(10))
            action = lambda: card.remote_restore("fake", backup, "r", tape, transport=stage)
            restore = action
        stage.calls.clear()
        return stage, backup, original, action, restore

    def test_reset_before_after_every_mutation_and_exhausted_resume(self):
        for phase in ("fixture-stage", "fixture-restore", "journey-restore"):
            with TemporaryDirectory() as tmp:
                stage, _, _, action, _ = self.scenario(Path(tmp), phase)
                action()
                mutations = sorted(set((op, path) for op, path in stage.calls
                                       if op in ("put", "delete-file", "delete-dir")))
            for op, path in mutations:
                for timing in ("before", "after", "exhausted"):
                    with self.subTest(phase=phase, op=op, path=path, timing=timing), TemporaryDirectory() as tmp:
                        stage, backup, original, action, restore = self.scenario(Path(tmp), phase)
                        method = "put" if op == "put" else "delete"
                        actual = getattr(stage, method)
                        remaining = [5 if timing == "exhausted" else 1]
                        def interrupt(target, *args):
                            this_op = "put" if method == "put" else "delete-" + args[0]
                            if target == path and this_op == op and remaining[0]:
                                remaining[0] -= 1
                                if timing == "after": actual(target, *args)
                                raise ConnectionResetError("injected " + timing + " " + op)
                            return actual(target, *args)
                        with mock.patch.object(stage, method, side_effect=interrupt):
                            if timing == "exhausted":
                                with self.assertRaises(ConnectionResetError): action()
                            else:
                                self.assertEqual(action()["status"], "PASS")
                        self.assertEqual(remaining[0], 0)
                        self.assertEqual(action()["status"], "PASS")
                        if phase == "fixture-stage":
                            self.assertEqual(action()["status"], "PASS")
                        restore()
                        restore()
                        self.assertEqual(stage.saves_tree(), original)

    def test_snapshot_partial_fetch_resumes_without_replacing_original(self):
        with TemporaryDirectory() as tmp:
            stage, backup = FakeStage(), Path(tmp) / "backup"
            stage.fail = ("fetch", stage.saves_root + "/keeper/level.dat")
            with self.assertRaises(OSError):
                card.remote_snapshot("fake", backup, "r", transport=stage)
            self.assertTrue((backup / "snapshot-journal.json").is_file())
            stage.fail = None
            self.assertEqual(card.remote_snapshot("fake", backup, "r", transport=stage)["status"], "PASS")
            self.assertEqual(card.remote_snapshot("fake", backup, "r", transport=stage)["status"], "PASS")
            stage.files[stage.saves_root + "/keeper/level.dat"] = b"foreign"
            with self.assertRaises(ValueError):
                card.remote_snapshot("fake", backup, "r", transport=stage)
            self.assertEqual((backup / "saves/keeper/level.dat").read_bytes(), b"keep")

    def test_incomplete_fixture_foreign_live_bytes_never_overwritten_or_deleted(self):
        with TemporaryDirectory() as tmp:
            stage, backup, _, action, restore = self.scenario(Path(tmp), "fixture-stage")
            path = stage.saves_root + "/CavEX Tutorial/level.dat"
            stage.fail = ("put", path)
            with self.assertRaises(OSError): action()
            stage.fail = None
            stage.put(path, b"foreign collision")
            stage.calls.clear()
            with self.assertRaisesRegex(ValueError, "unowned"): action()
            with self.assertRaisesRegex(ValueError, "unowned"): restore()
            self.assertEqual(stage.files[path], b"foreign collision")
            self.assertFalse(any(op in ("put", "delete-file") for op, p in stage.calls))

    def test_journey_resume_rejects_foreign_replacement_after_exhaustion(self):
        with TemporaryDirectory() as tmp:
            stage, _, _, action, _ = self.scenario(Path(tmp), "journey-restore")
            path = stage.saves_root + "/CavEX Tutorial/level.dat"
            stage.fail = ("delete-file", path)
            with self.assertRaises(OSError): action()
            stage.fail = None
            stage.files[path] = b"foreign replacement"
            stage.calls.clear()
            with self.assertRaisesRegex(ValueError, "unowned"): action()
            self.assertEqual(stage.files[path], b"foreign replacement")
            self.assertFalse(any(op.startswith("delete") or op == "put" for op, p in stage.calls))


    def test_whole_slot_admission_blocks_foreign_world_without_intents(self):
        for collision in ("ordinary", "quarantine", "case-alias"):
            with self.subTest(collision=collision), TemporaryDirectory() as tmp:
                stage, backup, _, action, restore = self.scenario(Path(tmp), "fixture-stage")
                with mock.patch.object(f, "remote_stage_uploads", side_effect=OSError("before first upload")):
                    with self.assertRaises(OSError): action()
                record = json.loads((backup / "fixture.json").read_text())
                self.assertEqual(record["created_files"], [])
                world = stage.saves_root + "/CavEX Tutorial"
                target = world + "/foreign.dat"
                if collision == "quarantine": target = record["quarantine_files"][0]
                if collision == "case-alias": target = stage.saves_root + "/cavex tutorial/foreign.dat"
                stage.put(target, b"foreign preserved")
                before = stage.saves_tree()
                local = card.inventory(backup)
                stage.calls.clear()
                for operation in (action, restore):
                    with self.assertRaisesRegex(ValueError, "unowned"): operation()
                    self.assertEqual(stage.saves_tree(), before)
                    self.assertEqual(card.inventory(backup), local)
                self.assertFalse(any(op == "put" or op.startswith("delete") for op, _ in stage.calls))

    def test_partial_intent_rejects_new_unexpected_paths_before_any_mutation(self):
        with TemporaryDirectory() as tmp:
            stage, backup, _, action, restore = self.scenario(Path(tmp), "fixture-stage")
            stage.fail = ("put", stage.saves_root + "/CavEX Tutorial/level.dat")
            with self.assertRaises(OSError): action()
            stage.fail = None
            self.assertTrue(json.loads((backup / "fixture.json").read_text())["created_files"])
            stage.put(stage.saves_root + "/CavEX Tutorial/foreign.dat", b"untouched")
            before = stage.saves_tree()
            stage.calls.clear()
            for operation in (action, restore):
                with self.assertRaisesRegex(ValueError, "unowned"): operation()
                self.assertEqual(stage.saves_tree(), before)
            self.assertFalse(any(op == "put" or op.startswith("delete") for op, _ in stage.calls))

    def test_complete_fixture_rejects_unexpected_descendant_before_mutating(self):
        with TemporaryDirectory() as tmp:
            stage, backup, _, action, restore = self.scenario(Path(tmp), "fixture-stage")
            action()
            foreign = stage.saves_root + "/CavEX Tutorial/foreign.dat"
            stage.put(foreign, b"preserved")
            before = stage.saves_tree()
            stage.calls.clear()
            for operation in (action, restore):
                with self.assertRaisesRegex(ValueError, "unowned"): operation()
                self.assertEqual(stage.saves_tree(), before)
            self.assertFalse(any(op == "put" or op.startswith("delete") for op, _ in stage.calls))

    def test_completed_restore_dryrun_receipts_are_readonly(self):
        for phase in ("fixture-stage", "journey-restore"):
            with self.subTest(phase=phase), TemporaryDirectory() as tmp:
                root = Path(tmp)
                stage, backup, _, action, restore = self.scenario(root, phase)
                action()
                restore()
                before = card.inventory(backup)
                remote = stage.saves_tree()
                stage.calls.clear()
                if phase == "fixture-stage":
                    result = f.remote_restore_fixture("fake", backup, "r", dry_run=True, transport=stage)
                else:
                    result = card.remote_restore("fake", backup, "r", root / "tape", dry_run=True, transport=stage)
                self.assertEqual(result["status"], "DRY_RUN")
                self.assertEqual(card.inventory(backup), before)
                self.assertEqual(stage.saves_tree(), remote)
                self.assertFalse(any(op == "put" or op.startswith("delete") for op, _ in stage.calls))

    def test_existing_valid_backups_dryrun_are_readonly_and_accurate(self):
        for phase in ("snapshot", "fixture"):
            for complete in (False, True):
                with self.subTest(phase=phase, complete=complete), TemporaryDirectory() as tmp:
                    root = Path(tmp)
                    if phase == "fixture":
                        stage, backup, _, action, _ = self.scenario(root, "fixture-stage")
                        if complete:
                            action()
                        else:
                            with mock.patch.object(f, "remote_stage_uploads", side_effect=OSError("before upload")):
                                with self.assertRaises(OSError): action()
                        fixture = root / "fixture"
                        dryrun = lambda: f.remote_corrupt_world("fake", backup, "r", fixture, dry_run=True, transport=stage)
                    else:
                        stage, backup = FakeStage(), root / "backup"
                        if not complete: stage.fail = ("fetch", stage.saves_root + "/keeper/level.dat")
                        try:
                            card.remote_snapshot("fake", backup, "r", transport=stage)
                        except OSError:
                            self.assertFalse(complete)
                        stage.fail = None
                        dryrun = lambda: card.remote_snapshot("fake", backup, "r", dry_run=True, transport=stage)
                    local = card.inventory(backup)
                    mtimes = {str(p): p.stat().st_mtime_ns for p in backup.rglob("*")}
                    remote = stage.saves_tree()
                    stage.calls.clear()
                    self.assertEqual(dryrun()["status"], "DRY_RUN")
                    self.assertEqual(card.inventory(backup), local)
                    self.assertEqual({str(p): p.stat().st_mtime_ns for p in backup.rglob("*")}, mtimes)
                    self.assertEqual(stage.saves_tree(), remote)
                    self.assertFalse(any(op == "put" or op.startswith("delete") for op, _ in stage.calls))

    def test_partial_put_scratch_bytes_resume_or_rollback(self):
        for phase in ("fixture-stage", "journey-restore"):
            for foreign in (False, True):
                with self.subTest(phase=phase, foreign=foreign), TemporaryDirectory() as tmp:
                    stage, _, original, action, restore = self.scenario(Path(tmp), phase)
                    path = stage.saves_root + "/CavEX Tutorial/level.dat"
                    actual = stage.put
                    def partial(target, payload):
                        if target == path:
                            actual(target + ".tmp", b"foreign" if foreign else payload[:3])
                            raise ConnectionResetError("interrupted temporary PUT")
                        return actual(target, payload)
                    with mock.patch.object(stage, "put", side_effect=partial):
                        with self.assertRaises((OSError, ValueError)): action()
                    if foreign:
                        with self.assertRaisesRegex(ValueError, "unowned"): action()
                        self.assertEqual(stage.files[path + ".tmp"], b"foreign")
                    else:
                        self.assertEqual(action()["status"], "PASS")
                        restore()
                        self.assertEqual(stage.saves_tree(), original)

    def test_journal_publication_interruption_retains_recoverable_state(self):
        for phase in ("fixture-stage", "journey-restore"):
            with self.subTest(phase=phase), TemporaryDirectory() as tmp:
                stage, backup, original, action, restore = self.scenario(Path(tmp), phase)
                writer = f.save_remote_record if phase == "fixture-stage" else card.atomic_json
                def interrupted(*args):
                    record = args[1]
                    if (phase == "fixture-stage" and record.get("complete")) or phase == "journey-restore":
                        raise OSError("injected journal publication interruption")
                    return writer(*args)
                module, name = (f, "save_remote_record") if phase == "fixture-stage" else (card, "atomic_json")
                with mock.patch.object(module, name, side_effect=interrupted):
                    with self.assertRaises(OSError): action()
                if phase == "journey-restore":
                    self.assertFalse(any(op.startswith("delete") or op == "put" for op, path in stage.calls))
                self.assertEqual(action()["status"], "PASS")
                restore()
                self.assertEqual(stage.saves_tree(), original)

    def test_exhausted_readback_after_put_resumes_from_published_bytes(self):
        with TemporaryDirectory() as tmp:
            stage, backup, original, action, restore = self.scenario(Path(tmp), "fixture-stage")
            path = stage.saves_root + "/CavEX Tutorial/level.dat"
            actual = stage.put
            def lost_readback(target, data):
                actual(target, data)
                stage.fail = ("fetch", target)
            with mock.patch.object(stage, "put", side_effect=lost_readback):
                with self.assertRaises(OSError): action()
            self.assertIn(path, stage.files)
            self.assertFalse(json.loads((backup / "fixture.json").read_text())["complete"])
            stage.fail = None
            self.assertEqual(action()["status"], "PASS")
            restore()
            self.assertEqual(stage.saves_tree(), original)

    def test_exhausted_absence_readback_after_delete_resumes(self):
        with TemporaryDirectory() as tmp:
            stage, backup, original, action, _ = self.scenario(Path(tmp), "journey-restore")
            actual = stage.delete
            def lost_readback(target, mode):
                actual(target, mode)
                stage.fail = ("tree", stage.saves_root)
            with mock.patch.object(stage, "delete", side_effect=lost_readback):
                with self.assertRaises(OSError): action()
            self.assertFalse((backup / "restored.json").exists())
            stage.fail = None
            self.assertEqual(action()["status"], "PASS")
            self.assertEqual(stage.saves_tree(), original)


class RetryBudgetTest(unittest.TestCase):
    def setUp(self):
        pause = mock.patch.object(f.time, "sleep")
        self.pause = pause.start()
        self.addCleanup(pause.stop)
        self.stage = f.StageTransport("fake")
        self.path = self.stage.saves_root + "/owned/file"

    def test_permanent_connect_failure_has_five_attempts_per_helper(self):
        actions = (lambda: f.remote_read(self.stage, "fetch", self.path),
                   lambda: f.remote_put_verified(self.stage, self.path, b"bytes"),
                   lambda: f.remote_delete_verified(self.stage, self.path, "file"),
                   lambda: self.stage.fetch(self.path))
        for action in actions:
            with self.subTest(action=action), mock.patch.object(f.socket, "create_connection",
                    side_effect=ConnectionResetError("permanent connect reset")) as connect:
                self.stage._closed_at.clear()
                self.pause.reset_mock()
                with self.assertRaises(ConnectionResetError): action()
                self.assertEqual(connect.call_count, 5)
                delays = [call.args[0] for call in self.pause.call_args_list]
                self.assertEqual(len(delays), 4)
                self.assertTrue(all(2.4 <= delay <= 2.5 for delay in delays[:3]), delays)
                self.assertEqual(delays[-1], 4.0)

    def test_permanent_fetch_truncation_uses_single_attempt_primitive(self):
        for action in (lambda: f.remote_read(self.stage, "fetch", self.path),
                       lambda: f.remote_put_verified(self.stage, self.path, b"bytes")):
            with self.subTest(action=action), mock.patch.object(self.stage, "_fetch_once",
                    side_effect=f.StageReadTruncated("permanent truncated read")) as fetch, \
                    mock.patch.object(self.stage, "fetch", side_effect=AssertionError("nested public retry")):
                with self.assertRaises(f.StageReadTruncated): action()
                self.assertEqual(fetch.call_count, 5)
        with mock.patch.object(self.stage, "saves_tree", side_effect=f.StageReadTruncated("tree read")) as tree:
            with self.assertRaises(f.StageReadTruncated):
                f.remote_delete_verified(self.stage, self.path, "file")
            self.assertEqual(tree.call_count, 5)

    def test_lost_mutation_reply_is_reconciled_without_repeating_mutation(self):
        stage = FakeStage()
        path = stage.saves_root + "/owned/file"
        stage.reset_once = ("put", path)
        f.remote_put_verified(stage, path, b"bytes")
        self.assertEqual(stage.calls.count(("put", path)), 1)
        self.assertEqual(stage.calls.count(("fetch", path)), 2)
        stage.calls.clear()
        stage.reset_once = ("delete-file", path)
        f.remote_delete_verified(stage, path, "file")
        self.assertEqual(stage.calls.count(("delete-file", path)), 1)
        self.assertEqual(stage.calls.count(("tree", stage.saves_root)), 2)

    def test_permanent_post_put_read_failure_stops_after_five_outer_attempts(self):
        stage = FakeStage()
        path = stage.saves_root + "/owned/file"
        actual = stage.put
        def put_then_fail_read(target, payload):
            actual(target, payload)
            stage.fail = ("fetch", path)
        with mock.patch.object(stage, "put", side_effect=put_then_fail_read):
            with self.assertRaises(OSError): f.remote_put_verified(stage, path, b"bytes")
        self.assertEqual(stage.calls.count(("put", path)), 1)
        self.assertEqual(stage.calls.count(("fetch", path)), 6)
        stage.fail = None
        f.remote_put_verified(stage, path, b"bytes")
        self.assertEqual(stage.calls.count(("put", path)), 1)


class ScriptSocket:
    """Raw stream fake, binary bytes immediately follow the JSON newline."""
    def __init__(self, replies):
        self.data = bytearray()
        for r in replies:
            self.data.extend(r if isinstance(r, bytes) else (json.dumps(r)+"\n").encode())
        self.sent = bytearray()

    def __enter__(self): return self
    def __exit__(self, *args): pass
    def sendall(self, data): self.sent.extend(data)
    def recv(self, size):
        result = bytes(self.data[:size])
        del self.data[:size]
        return result


class TransportWireTest(unittest.TestCase):
    def setUp(self):
        pause = mock.patch.object(f.time, "sleep")
        pause.start()
        self.addCleanup(pause.stop)
        self.stage = f.StageTransport("fake")
        self.hello = dict(status="PASS", capabilities=["put", "fetch", "delete",
                          "saves-list", "saves-hash", "spaced-paths"])

    def wire(self, *replies):
        sock = ScriptSocket([self.hello, dict(status="PASS"), *replies])
        patch = mock.patch.object(f.socket, "create_connection", return_value=sock)
        patch.start()
        self.addCleanup(patch.stop)
        return sock

    def test_usb_transport_reads_writes_and_binds_tree_reply(self):
        self.stage = f.StageTransport("fake", device="usb")
        root = "usb:/apps/cavex-recrafted/saves"
        path = root + "/tutorial/empty"
        data = b"USB evidence"
        sock = self.wire(dict(status="PASS", bytes=len(data), sha256=f.sha(data)), data)
        self.assertEqual(self.stage.fetch(path), data)
        self.assertIn(("CWFETCH1 " + path + "\n").encode(), sock.sent)
        sock = self.wire(dict(status="PASS", bytes=0, sha256=f.sha(b"")))
        self.stage.put(path, b"")
        self.assertIn((" " + path + "\n").encode(), sock.sent)
        sock = self.wire(dict(status="PASS"))
        self.stage.delete(path, "file")
        self.assertIn(("CWDELETE1 file " + path + "\n").encode(), sock.sent)
        reply = dict(status="PASS", root_abs=root, mode="tree", entries=[], count=0,
                     trailer_status="PASS")
        sock = self.wire(reply)
        self.assertEqual(self.stage.saves_tree(), {})
        self.assertIn(b"CWSAVES1 usb:/apps/cavex-recrafted/saves 0 1 tree\n", sock.sent)
        self.wire({**reply, "root_abs": f.REMOTE_SAVES})
        with self.assertRaises(ValueError): self.stage.saves_tree()
        self.wire(dict(status="FAIL", reason="device_missing"))
        with self.assertRaisesRegex(ValueError, "device_missing"): self.stage.fetch(path)
        sock = self.wire(dict(status="PASS", root_abs=root, name_hex=b"tutorial".hex(),
                              files=[], count=0))
        self.assertEqual(self.stage.hashes("tutorial"), {})
        self.assertIn(("CWSAVES1 " + root + " 0 1 hash ").encode(), sock.sent)
        sock = self.wire(dict(status="PASS", root_abs=root, offset=0, entries=[], count=0,
                              total=0, next=-1, all_fnv1a="0", trailer_status="PASS", stat_failed=0))
        self.assertEqual(self.stage.worlds(), set())
        self.assertIn(("CWSAVES1 " + root + " 0 256 plain\n").encode(), sock.sent)

    def test_app_texturepacks_tree_is_read_only_and_bound_to_its_root(self):
        root = f.APP_TEXTUREPACKS_ROOT
        entries = [dict(rel_path_hex=n.encode().hex(), bytes=b, sha256=h) for n, b, h in (
            ("Beta-1.7.3", 0, None), ("Beta-1.7.3/terrain.png", 7, "ab" * 32),
            (".beta-import-swap", 2, "cd" * 32), (".beta-import-tmp-1", 0, None))]
        reply = dict(status="PASS", root_abs=root, mode="tree", entries=entries,
                     count=len(entries), trailer_status="PASS")
        sock = self.wire(reply)
        tree = self.stage.app_texturepacks_tree()
        self.assertEqual(sock.sent.count(b"\n"), 3)  # HELLO, AUTH, one list; no PUT/DELETE
        self.assertIn(b"CWSAVES1 recrafted_texturepacks 0 1 tree\n", sock.sent)
        self.assertEqual(tree[".beta-import-swap"], dict(sha256="cd" * 32, bytes=2))
        self.assertEqual(tree[".beta-import-tmp-1"], dict(sha256=None, bytes=0))
        self.assertEqual(len(tree), 4)
        # A reply for another root, a torn trailer, or a path escaping the root is refused.
        for bad in ({**reply, "root_abs": f.REMOTE_SAVES}, {**reply, "trailer_status": None},
                    {**reply, "entries": [dict(rel_path_hex=b"../saves/w".hex(), bytes=1,
                                               sha256="ab" * 32)], "count": 1},
                    {**reply, "entries": [dict(rel_path_hex=b"a/trailing.".hex(), bytes=1,
                                               sha256="ab" * 32)], "count": 1}):
            self.wire(bad)
            with self.assertRaises(ValueError): self.stage.app_texturepacks_tree()
        self.wire(dict(status="FAIL", reason="root_missing"))
        self.assertIsNone(self.stage.app_texturepacks_tree(allow_missing=True))
        with self.assertRaises(ValueError):
            f.StageTransport("fake", device="usb").app_texturepacks_tree()

    def test_every_tree_call_is_bound_to_its_own_root(self):
        # saves_tree (b68dry/b68verify path) gets the same out-of-root check.
        root = f.REMOTE_SAVES
        def reply(*names):
            entries = [dict(rel_path_hex=n.encode().hex(), bytes=1, sha256="ab" * 32) for n in names]
            return dict(status="PASS", root_abs=root, mode="tree", entries=entries,
                        count=len(entries), trailer_status="PASS")
        self.wire(reply("World/level.dat"))
        self.assertEqual(list(self.stage.saves_tree()), ["World/level.dat"])
        for bad in ("../texturepacks/x", "World/../../boot.dol", "/abs", "World//x",
                    "World/trailing.", "World/a:b", ""):
            with self.subTest(name=bad):
                self.wire(reply(bad))
                with self.assertRaises(ValueError): self.stage.saves_tree()
        # 240/241 boundary on the full path.
        rl = len(root) + 1
        self.wire(reply("a" * (240 - rl)))
        self.assertEqual(len(next(iter(self.stage.saves_tree()))) + rl, 240)
        self.wire(reply("a" * (241 - rl)))
        with self.assertRaises(ValueError): self.stage.saves_tree()

    def test_largest_server_tree_reply_fits_the_reader_cap(self):
        # Shortest legacy root, 4096 files, 240-byte paths, 7-digit sizes.
        self.stage.root_selector, self.stage.saves_root = "saves", "sd:/saves"
        rel = 240 - len("sd:/saves/")
        names = ["a" * (rel - 4) + "%04d" % i for i in range(4096)]
        entries = [dict(rel_path_hex=n.encode().hex(), bytes=8 * 1024 * 1024 - 1,
                        sha256="ab" * 32) for n in names]
        r = dict(status="PASS", mode="tree", root_abs="sd:/saves", entries=entries,
                 count=4096, trailer_status="PASS")
        raw = json.dumps(r, separators=(",", ":")).encode() + b"\n"
        self.assertGreater(len(raw), f.STAGE_REPLY_MAX)       # old 2 MiB cap fails
        self.assertLessEqual(len(raw), f.STAGE_TREE_REPLY_MAX)
        sock = ScriptSocket([self.hello, dict(status="PASS"), raw])
        with mock.patch.object(f.socket, "create_connection", return_value=sock):
            self.assertEqual(len(self.stage.saves_tree()), 4096)

    def test_app_texturepacks_put_and_delete_of_root_are_refused(self):
        root = f.APP_TEXTUREPACKS_ROOT
        for path in (root, root + "/"):
            self.wire(dict(status="FAIL", reason="bad_target", bytes=0))
            with self.assertRaises(ValueError): self.stage.put(path, b"x")
            self.wire(dict(status="FAIL", reason="bad_target", bytes=0))
            with self.assertRaises(ValueError): self.stage.delete(path, "tree")

    def test_invalid_device_refused_without_connecting(self):
        with mock.patch.object(f.socket, "create_connection") as connect:
            for device in ("USB", "usb:", "../usb", "other"):
                with self.assertRaises(ValueError): f.StageTransport("fake", device=device)
            connect.assert_not_called()

    def test_custom_transport_port_and_invalid_ports(self):
        with mock.patch.object(f.socket, "create_connection") as connect:
            for port in (0, 65536, -1, True, "39019"):
                with self.assertRaises(ValueError): f.StageTransport("fake", device="usb", port=port)
            connect.assert_not_called()
            self.stage = f.StageTransport("fake", device="usb", port=40001)
            connect.return_value = ScriptSocket([self.hello, dict(status="PASS"),
                dict(status="PASS", bytes=0, sha256=f.sha(b""))])
            self.assertEqual(self.stage.fetch("usb:/apps/cavex-recrafted/evidence"), b"")
            connect.assert_called_once_with(("fake", 40001), timeout=30)

    def test_explicit_device_path_aliases_refused_before_connect(self):
        with mock.patch.object(f.socket, "create_connection") as connect:
            for path in ("USB:/apps/cavex-recrafted/file", "usb:apps/cavex-recrafted/file",
                         "usb:/apps//cavex-recrafted/file", "usb:/apps/cavex-recrafted/../file",
                         "usb:/apps/cavex-recrafted/file.", "usb:/apps/cavex-recrafted/file ",
                         "usb:/apps/cavex-recrafted/a\\b", "usb:/apps/cavex-recrafted/" + "a"*230):
                for action in (lambda: self.stage.fetch(path),
                               lambda: self.stage.put(path, b""),
                               lambda: self.stage.delete(path, "file")):
                    with self.subTest(path=path), self.assertRaises(ValueError): action()
            connect.assert_not_called()
        for path in ("usb:/apps/CavEX/boot.dol", "usb:/config_wii.json", "usb:/saves/world/file",
                     "usb:/texturepacks/pack/title.png", "usb:/assets/title.png",
                     "usb:/apps/cavex-recrafted/.migration-v1/report"):
            self.wire(dict(status="PASS", bytes=0, sha256=f.sha(b"")))
            self.assertEqual(self.stage.fetch(path), b"")

    def test_fetch_hash_and_explicit_absence(self):
        data = b'\x00\n{"binary":"not a line"}\xff'
        sock = self.wire(dict(status="PASS", bytes=len(data), sha256=f.sha(data)), data)
        self.assertEqual(self.stage.fetch("owned"), data)
        self.assertFalse(sock.data)
        self.wire(dict(status="FAIL", reason="open_failed"))
        self.assertIsNone(self.stage.fetch("missing"))
        for reply in (dict(status="FAIL", reason="read_failed"),
                      dict(status="ERROR", reason="open_failed"),
                      dict(status="PASS", bytes=1, sha256="wrong")):
            with self.subTest(reply=reply):
                self.wire(reply, b"x")
                with self.assertRaises(ValueError): self.stage.fetch("file")
        self.wire(dict(status="PASS", bytes=100, sha256=f.sha(b"short")), b"short")
        with self.assertRaisesRegex(ValueError, "truncated"): self.stage.fetch("file")

    def test_complete_tree_wire_refuses_duplicates_bad_trailers_and_old_server(self):
        entry = dict(rel_path_hex=b"tutorial/empty".hex(), bytes=0, sha256=None)
        reply = dict(status="PASS", root_abs=f.REMOTE_SAVES, mode="tree",
                     entries=[entry], count=1, trailer_status="PASS")
        sock = self.wire(reply)
        self.assertEqual(self.stage.saves_tree(), {"tutorial/empty":dict(bytes=0, sha256=None)})
        self.assertIn(b"CWSAVES1 recrafted 0 1 tree\n", sock.sent)
        for bad in ({**reply, "count":2}, {**reply, "trailer_status":"FAIL"},
                    {**reply, "root_abs":"sd:/saves"}, {**reply, "entries":[entry,entry], "count":2},
                    dict(status="FAIL", reason="bad_mode")):
            self.wire(bad)
            with self.assertRaises(ValueError): self.stage.saves_tree()
        self.wire(dict(status="PASS", bytes=0, sha256=f.sha(b"")))
        self.assertEqual(self.stage.fetch("empty"), b"")
        sock = self.wire(dict(status="PASS", bytes=0, sha256=f.sha(b"")))
        self.stage.put("empty", b"")
        self.assertIn(b"CWSTAGE4 0 ", sock.sent)

    def test_put_acknowledgements_and_final_hash(self):
        data = b"x"*9000
        sock = self.wire(dict(status="CHUNK", bytes=4096), dict(status="CHUNK", bytes=8192),
                         dict(status="CHUNK", bytes=9000),
                         dict(status="PASS", bytes=9000, sha256=f.sha(data)))
        self.stage.put("owned", data)
        self.assertIn(b"CWSTAGE4 9000 ", sock.sent)
        self.assertFalse(sock.data)
        for replies in ([dict(status="FAIL", reason="write_failed")],
                        [dict(status="CHUNK", bytes=99999)],
                        [dict(status="CHUNK", bytes=1), dict(status="PASS", bytes=1, sha256="wrong")]):
            with self.subTest(replies=replies):
                self.wire(*replies)
                with self.assertRaises(ValueError): self.stage.put("file", b"x")

    def test_handshake_and_delete_failures(self):
        with mock.patch.dict(f.os.environ, {"CW_STAGE_TOKEN":"unit-token"}):
            sock = self.wire(dict(status="PASS"))
            self.stage.delete("owned", "file")
            self.assertIn(b"CWAUTH1 unit-token\n", sock.sent)
        self.wire(dict(status="FAIL", reason="not_empty"))
        with self.assertRaises(ValueError): self.stage.delete("owned", "dir")
        with self.assertRaises(ValueError): self.stage.delete("owned", "tree")
        for replies in ([dict(status="PASS", capabilities=[])],
                        [self.hello, dict(status="FAIL", reason="auth_failed")],
                        [b"truncated"], [b"not JSON\n"]):
            with self.subTest(replies=replies):
                with mock.patch.object(f.socket, "create_connection", return_value=ScriptSocket(replies)):
                    with self.assertRaises(ValueError): self.stage.worlds()

    def test_listing_paging_and_read_errors(self):
        def page(offset, names, next_offset, view="abc"):
            return dict(status="PASS", root_abs=f.REMOTE_SAVES, offset=offset,
                        entries=[dict(stat_ok=True, name_hex=n.hex()) for n in names],
                        count=len(names), total=2, next=next_offset, all_fnv1a=view,
                        trailer_status="PASS", stat_failed=0)
        a = page(0, [b"CAVEX Tutorial"], 1)
        b = page(1, [b"opaque\xff"], -1)
        sockets = [ScriptSocket([self.hello, dict(status="PASS"), p]) for p in (a,b)]
        with mock.patch.object(f.socket, "create_connection", side_effect=sockets):
            self.assertIn("cavex tutorial", self.stage.worlds())
        for reply in (dict(status="FAIL", reason="root_missing"),
                      {**a, "trailer_status":"list_error"}, {**a, "stat_failed":1},
                      {**a, "count":99}, {**a, "next":0}):
            with self.subTest(reply=reply):
                self.wire(reply)
                with self.assertRaises(ValueError): self.stage.worlds()
        sockets = [ScriptSocket([self.hello, dict(status="PASS"), p])
                   for p in (a, {**b, "all_fnv1a":"changed"})]
        with mock.patch.object(f.socket, "create_connection", side_effect=sockets):
            with self.assertRaisesRegex(ValueError, "changed"): self.stage.worlds()


class ReconnectPeer:
    """B8 input: abort a connection accepted too soon after the prior close."""
    def __init__(self, reset_first=False, reset_always=False, reset_command=False):
        self.reset_first = reset_first
        self.reset_always = reset_always
        self.reset_command = reset_command
        self.closed = None
        self.accepted = self.resets = 0
        self.gaps = []
        self.commands = []
        self.errors = []
        self.stop = threading.Event()

    def __enter__(self):
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.port = self.listener.getsockname()[1]
        self.listener.listen()
        self.listener.settimeout(.05)
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()
        return self

    def __exit__(self, *args):
        self.stop.set()
        self.thread.join(3)
        self.listener.close()
        assert not self.thread.is_alive(), "loopback helper did not stop"
        assert not self.errors, self.errors

    def reset(self, conn):
        self.resets += 1
        fmt = "HH" if sys.platform == "win32" else "ii"
        conn.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack(fmt, 1, 0))

    def serve(self):
        while not self.stop.is_set():
            try:
                conn, _ = self.listener.accept()
            except socket.timeout:
                continue
            try:
                with conn:
                    conn.settimeout(3)
                    self.accepted += 1
                    gap = None if self.closed is None else time.monotonic() - self.closed
                    if gap is not None:
                        self.gaps.append(gap)
                    if (self.reset_always or (self.reset_first and self.accepted == 1)
                            or (gap is not None and gap < .150)):
                        self.reset(conn)
                    else:
                        self.handle(conn)
            except BaseException as exc:
                self.errors.append(repr(exc))
            finally:
                self.closed = time.monotonic()

    def handle(self, conn):
        def line():
            raw = bytearray()
            while not raw.endswith(b"\n"):
                part = conn.recv(1)
                assert part, "client closed before command"
                raw.extend(part)
            return raw.decode("ascii").strip()
        def reply(**values):
            conn.sendall((json.dumps(dict(status="PASS", **values)) + "\n").encode())
        assert line() == "CWHELLO1"
        reply(capabilities=["put", "fetch", "delete", "saves-list", "saves-hash", "spaced-paths"])
        assert line().startswith("CWAUTH1")
        reply()
        command = line()
        self.commands.append(command)
        if self.reset_command:
            self.reset(conn)
            return
        assert command == "CWSAVES1 recrafted 0 1 tree", command
        reply(root_abs=f.REMOTE_SAVES, mode="tree", trailer_status="PASS", count=0, entries=[])


class StageReconnectTest(unittest.TestCase):
    def test_b8_close_gap_across_transport_instances(self):
        with ReconnectPeer() as peer:
            for _ in range(3):
                stage = f.StageTransport("127.0.0.1", port=peer.port)
                self.assertEqual(stage.saves_tree(), {})
            self.assertEqual(peer.accepted, 3)
            self.assertEqual(peer.resets, 0)
            self.assertTrue(all(gap >= .150 for gap in peer.gaps), peer.gaps)

    def test_hello_reset_retries_before_operation(self):
        with ReconnectPeer(reset_first=True) as peer, redirect_stderr(io.StringIO()) as log:
            stage = f.StageTransport("127.0.0.1", port=peer.port)
            self.assertEqual(stage.saves_tree(), {})
            self.assertEqual(peer.accepted, 2)
            self.assertEqual(peer.resets, 1)
            self.assertEqual(len(peer.commands), 1)
            self.assertIn("retry 1/4", log.getvalue())
            self.assertIn("command=CWHELLO1", log.getvalue())

    def test_persistent_reset_is_bounded_and_never_passes(self):
        # Shorten only the fault test's gap; real sockets still reset every HELLO.
        with ReconnectPeer(reset_always=True) as peer, redirect_stderr(io.StringIO()) as log:
            stage = f.StageTransport("127.0.0.1", port=peer.port)
            with mock.patch.object(f.time, "sleep"):
                with self.assertRaises(ConnectionResetError):
                    stage.saves_tree()
            self.assertEqual(peer.accepted, 5)
            self.assertEqual(peer.commands, [])
            self.assertEqual(log.getvalue().count("retry "), 4)

    def test_refused_backoff_and_nonretryable_errors(self):
        stage = f.StageTransport("refused-only")
        with mock.patch.object(f.socket, "create_connection", side_effect=ConnectionRefusedError("refused")) as connect:
            with mock.patch.object(f.time, "sleep") as pause, redirect_stderr(io.StringIO()) as log:
                with self.assertRaises(ConnectionRefusedError):
                    stage.saves_tree()
                self.assertEqual(connect.call_count, 5)
                self.assertEqual(log.getvalue().count("retry "), 4)
                self.assertGreaterEqual(pause.call_args_list[-1].args[0], 4)
        with mock.patch.object(f.socket, "create_connection", side_effect=TimeoutError("timeout")) as connect:
            with mock.patch.object(f.time, "sleep"), redirect_stderr(io.StringIO()):
                with self.assertRaises(TimeoutError): stage.saves_tree()
                self.assertEqual(connect.call_count, 1)

    def test_authenticated_mutation_reset_is_not_replayed(self):
        with ReconnectPeer(reset_command=True) as peer, redirect_stderr(io.StringIO()) as log:
            stage = f.StageTransport("127.0.0.1", port=peer.port)
            with self.assertRaises(ConnectionResetError): stage.delete("owned", "file")
            self.assertEqual(peer.accepted, 1)
            self.assertEqual(peer.commands, ["CWDELETE1 file owned"])
            self.assertNotIn("retry ", log.getvalue())


if __name__ == "__main__":
    unittest.main()
