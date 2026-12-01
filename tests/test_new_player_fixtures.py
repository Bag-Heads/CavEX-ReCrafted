import gzip
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import new_player_fixtures as f
import check_trace_growth as trace


def world_fixture(root):
    root.mkdir()
    def named(tag, name, payload):
        name = name.encode()
        return bytes([tag]) + struct.pack(">H", len(name)) + name + payload
    data = named(3, "SpawnX", struct.pack(">i", -1)) + named(3, "SpawnZ", struct.pack(">i", 0))
    data += named(3, "CaveWiiSaveVersion", struct.pack(">i", 5))
    data += named(3, "CaveWiiGenerator", struct.pack(">i", 1))
    (root / "level.dat").write_bytes(gzip.compress(named(10, "", named(10, "Data", data+b"\0")+b"\0")))
    (root / "region").mkdir()
    raw = bytearray(4*4096)
    # Chunk (-1,0), negative spawn tests floor and region-local indexing.
    raw[31*4:32*4] = (2*256+1).to_bytes(4, "big")
    raw[30*4:31*4] = (3*256+1).to_bytes(4, "big")
    raw[8192:8197] = b"\0\0\0\x05\x02"
    raw[12288:12293] = b"\0\0\0\x05\x02"
    (root / "region/r.-1.0.mcr").write_bytes(raw)
    return root


class FixtureToolsTest(unittest.TestCase):
    def test_corrupt_one_copied_record_and_restore(self):
        with TemporaryDirectory() as tmp:
            root=Path(tmp); card=root/"card"; card.mkdir(); backup=root/"backup"
            fixture=world_fixture(root/"world")
            original=f.inventory(fixture)
            (card/"untouched").write_bytes(b"keep")
            before=f.inventory(card)
            result=f.corrupt_world(card,backup,"r7",fixture,dry_run=True)
            self.assertEqual(result["status"],"DRY_RUN")
            self.assertFalse(backup.exists()); self.assertEqual(f.inventory(card),before)
            result=f.corrupt_world(card,backup,"r7",fixture)
            self.assertEqual(result["chunk"],[-1,0])
            dest=card/"apps/cavex-recrafted/saves/CavEX Tutorial"
            a=(fixture/"region/r.-1.0.mcr").read_bytes()
            b=(dest/"region/r.-1.0.mcr").read_bytes()
            self.assertEqual(a[:8192],b[:8192]); self.assertEqual(a[8196:],b[8196:])
            self.assertEqual(int.from_bytes(b[8192:8196],"big"),4097)
            self.assertEqual(f.inventory(fixture),original)
            with self.assertRaises(ValueError): f.verify_recovery(backup,"r7")
            q=dest/"quarantine/DIM0"; q.mkdir(parents=True)
            (q/"one.bin").write_bytes((dest/"npj-damaged.bin").read_bytes())
            self.assertEqual(f.verify_recovery(backup,"r7")["status"],"PASS")
            (q/"two.bin").write_bytes(b"unexpected")
            with self.assertRaises(ValueError): f.verify_recovery(backup,"r7")
            (q/"two.bin").unlink(); (q/"one.bin").write_bytes(b"wrong")
            with self.assertRaises(ValueError): f.verify_recovery(backup,"r7")
            f.restore_fixture(backup,"r7",True); self.assertTrue(dest.exists())
            f.restore_fixture(backup,"r7")
            self.assertEqual(f.inventory(card),before)

    def test_overlapping_records_and_unsafe_inputs_refused(self):
        with TemporaryDirectory() as tmp:
            root=Path(tmp); card=root/"card"; card.mkdir(); fixture=world_fixture(root/"world")
            region=fixture/"region/r.-1.0.mcr"
            raw=bytearray(region.read_bytes()); raw[30*4:31*4]=raw[31*4:32*4]; region.write_bytes(raw)
            with self.assertRaises(ValueError): f.corrupt_world(card,root/"backup","r",fixture)
            self.assertFalse((root/"backup").exists()); self.assertEqual(list(card.iterdir()),[])
            with self.assertRaises(ValueError): f.corrupt_world(card,root/"backup","r",fixture,slot="../bad")
            with self.assertRaises(ValueError): f.fixture_inputs(card,root/"backup",root)

    def test_migration_winner_originals_sentinels_restore(self):
        with TemporaryDirectory() as tmp:
            root=Path(tmp); card=root/"card"; card.mkdir(); backup=root/"backup"
            (card/"apps").mkdir(); (card/"apps/cavex").mkdir()
            (card/"apps/cavex/keeper").write_bytes(b"preexisting")
            (card/"other-project").write_bytes(b"untouched")
            (card/"apps/cavex-recrafted/assets").mkdir(parents=True)
            (card/"apps/cavex-recrafted/assets/terrain.png").write_bytes(b"installed release asset")
            before=f.inventory(card)
            fixture=world_fixture(root/"world")
            dol=root/"fixture.dol"; dol.write_bytes(b"fixture only")
            config=Path(__file__).resolve().parent/"fixtures/storage_migration/config-0.1.1.json"
            args=(card,backup,"r4",fixture,dol,config)
            f.stage_migration(*args,dry_run=True)
            self.assertEqual(f.inventory(card),before); self.assertFalse(backup.exists())
            f.stage_migration(*args)
            self.assertIn("cavex", [p.name for p in (card/"apps").iterdir()])
            legacy=card/"apps/cavex"; home=card/"apps/cavex-recrafted"
            self.assertEqual((home/"assets/terrain.png").read_bytes(),b"installed release asset")
            with self.assertRaises(FileNotFoundError): f.verify_migration(backup,"r4")
            shutil.copyfile(legacy/"config.json",home/"config.json")
            shutil.copytree(legacy/"saves/NPJ migration world",home/"saves/NPJ migration world")
            receipt=home/".migration-v1/complete.txt"; receipt.parent.mkdir()
            receipt.write_text("ReCrafted migration 1\nbuild test\ncopied config.json -> config.json\n"
                               "copied saves/NPJ migration world -> saves/NPJ migration world\n"
                               "summary copied=2 conflicts=0 excluded=2\n")
            self.assertEqual(f.verify_migration(backup,"r4")["status"],"PASS")
            shutil.copyfile(card/"config.json",home/"config.json")
            with self.assertRaisesRegex(ValueError,"did not win"): f.verify_migration(backup,"r4")
            shutil.copyfile(legacy/"config.json",home/"config.json")
            (legacy/"upstream-test.txt").write_bytes(b"broken")
            with self.assertRaisesRegex(ValueError,"originals changed"): f.verify_migration(backup,"r4")
            f.restore_fixture(backup,"r4")
            self.assertEqual(f.inventory(card),before)

    def test_snapshot_refusals_preflight_and_partial_restore(self):
        with TemporaryDirectory() as tmp:
            root=Path(tmp); card=root/"card"; card.mkdir()
            (card/"saves").mkdir(); (card/"saves/keeper").write_bytes(b"original")
            before=f.inventory(card); backup=root/"backup"
            f.begin(card,backup,"r",["saves"],"partial",False)
            (card/"saves/keeper").write_bytes(b"interrupted")
            with self.assertRaises(ValueError): f.restore_fixture(backup,"wrong")
            f.restore_fixture(backup,"r")
            self.assertEqual(f.inventory(card),before)
            with self.assertRaises(ValueError): f.restore_fixture(backup,"r")
            backup=root/"backup2"
            f.begin(card,backup,"r",["saves"],"partial",False)
            (backup/"0/keeper").write_bytes(b"bad backup")
            with self.assertRaisesRegex(ValueError,"corrupted"): f.restore_fixture(backup,"r")
            self.assertEqual(f.inventory(card),before)
            with self.assertRaises(ValueError): f.begin(card,card/"backup","r",["saves"],"x",False)
            with self.assertRaises(ValueError): f.folded(card,"../outside")

    def test_links_refused_before_any_mutation(self):
        with TemporaryDirectory() as tmp:
            root=Path(tmp); card=root/"card"; card.mkdir(); outside=root/"outside"; outside.mkdir()
            try: (card/"apps").symlink_to(outside,target_is_directory=True)
            except OSError: self.skipTest("host does not permit symlink creation")
            with self.assertRaises(ValueError): f.begin(card,root/"backup","r",["apps/CavEX"],"x",False)
            self.assertEqual(list(outside.iterdir()),[]); self.assertFalse((root/"backup").exists())

    def test_casefold_and_link_preflight_without_host_privileges(self):
        with TemporaryDirectory() as tmp:
            root=Path(tmp); card=root/"card"; card.mkdir(); (card/"apps").mkdir()
            before=f.inventory(card)
            with mock.patch.object(f,"is_link",side_effect=lambda p: Path(p)==card/"apps"):
                with self.assertRaisesRegex(ValueError,"links/junctions"):
                    f.begin(card,root/"backup","r",["apps/CavEX"],"x",False)
            with mock.patch.object(Path,"iterdir",return_value=iter([card/"apps",card/"APPS"])):
                with self.assertRaisesRegex(ValueError,"casefold"):
                    f.folded(card,"apps/CavEX")
            self.assertFalse((root/"backup").exists()); self.assertEqual(f.inventory(card),before)

    def test_trace_sizes_and_new_deleted_same_size_changes(self):
        for mutation in ("none","grow","new","delete","rewrite"):
            with self.subTest(mutation=mutation), TemporaryDirectory() as tmp:
                root=Path(tmp); card=root/"card"; card.mkdir(); manifest=root/"trace.json"
                p=card/"cw_trace_client.txt"; p.write_bytes(b"abc")
                trace.run("before",card,manifest,"r9",True); self.assertFalse(manifest.exists())
                trace.run("before",card,manifest,"r9")
                if mutation=="grow": p.write_bytes(b"abcd")
                if mutation=="rewrite": p.write_bytes(b"xyz")
                if mutation=="new": (card/"cw_trace_new.txt").write_bytes(b"new")
                if mutation=="delete": p.unlink()
                if mutation=="none": self.assertEqual(trace.run("after",card,manifest,"r9")["status"],"PASS")
                else:
                    with self.assertRaisesRegex(ValueError,"changed"): trace.run("after",card,manifest,"r9")
                with self.assertRaises(ValueError): trace.run("after",card,manifest,"wrong")

    def test_boot_tel_and_online_trace_growth_cli_fails(self):
        tool=Path(__file__).resolve().parents[1]/"tools/check_trace_growth.py"
        for folder in ("", "apps/cavex-recrafted", "apps/CavEX"):
            for name in ("cw_boot_trace.txt", "cw_tel_trace.txt", "cw_trace_client.txt",
                         "cw_canary_trace.txt"):
                with self.subTest(folder=folder,name=name), TemporaryDirectory() as tmp:
                    root=Path(tmp); card=root/"card"; card.mkdir()
                    p=card/folder/name; p.parent.mkdir(parents=True,exist_ok=True)
                    p.write_bytes(b"before\n")
                    args=[sys.executable,str(tool),"before","--card",str(card),
                          "--manifest",str(root/"trace.json"),"--run-id","r9"]
                    before=subprocess.run(args,capture_output=True,text=True)
                    self.assertEqual(before.returncode,0,before.stderr)
                    p.write_bytes(p.read_bytes()+b"simulated boot writer\n")
                    args[2]="after"
                    after=subprocess.run(args,capture_output=True,text=True)
                    self.assertNotEqual(after.returncode,0,after.stdout)
                    self.assertIn(name,after.stderr)
                    self.assertIn("changed",after.stderr)

    def test_cli_dry_run_and_restore(self):
        with TemporaryDirectory() as tmp:
            root=Path(tmp); card=root/"card"; card.mkdir(); fixture=world_fixture(root/"world")
            tool=Path(__file__).resolve().parents[1]/"tools/new_player_card.py"
            args=[sys.executable,str(tool),"corrupt-world","--card",str(card),"--backup",str(root/"backup"),
                  "--run-id","cli","--world-fixture",str(fixture)]
            r=subprocess.run(args+["--dry-run"],capture_output=True,text=True)
            self.assertEqual(r.returncode,0,r.stderr); self.assertIn("DRY_RUN",r.stdout)
            self.assertEqual(list(card.iterdir()),[])
            r=subprocess.run(args,capture_output=True,text=True)
            self.assertEqual(r.returncode,0,r.stderr)
            r=subprocess.run([sys.executable,str(tool),"restore-fixture","--backup",str(root/"backup"),
                              "--run-id","cli"],capture_output=True,text=True)
            self.assertEqual(r.returncode,0,r.stderr); self.assertEqual(list(card.iterdir()),[])


if __name__ == "__main__":
    unittest.main()
