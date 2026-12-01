"""Synthetic controls for the independent save-format/privacy and corpus gates."""
import copy
from contextlib import redirect_stdout
import importlib.util
import io
import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("oldsaves", ROOT / "tools/oldsaves.py")
o = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(o)


class OldsavesGate(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="cw-oldsaves-controls-")
        self.addCleanup(self.temp.cleanup)
        self.world = Path(self.temp.name) / "world"
        o.make_fixture(self.world, "current")
        self.file = self.world / "region/r.0.0.mcr"

    def test_frozen_synthetic_inputs(self):
        profiles = json.loads(o.FORMATS.read_text())
        for version, profile in profiles.items():
            with tempfile.TemporaryDirectory(prefix="cw-oldsaves-pin-") as tmp:
                world = Path(tmp) / "world"
                o.make_fixture(world, version)
                self.assertEqual(o.fixture_digest(world), profile["fixture_sha256"])

    def test_bad_region_headers_refuse(self):
        original = self.file.read_bytes()
        corrupt = []
        b = bytearray(original)
        struct.pack_into(">I", b, 0, 0x101)  # record in header
        corrupt.append(b)
        b = bytearray(original)
        b[4:8] = b[:4]  # two chunks own one sector
        corrupt.append(b)
        b = bytearray(original)
        offset = struct.unpack_from(">I", b, 0)[0] >> 8
        b[offset * 4096 + 4] = 3  # unknown codec
        corrupt.append(b)
        corrupt.append(original[:-1])
        for payload in corrupt:
            self.file.write_bytes(payload)
            with self.assertRaises(ValueError):
                o.regions(self.world)
        self.file.write_bytes(original)
        self.assertEqual(len(o.regions(self.world)), 18)

    def test_payload_change_and_missing_chunk_refuse(self):
        before = o.regions(self.world)
        after = copy.deepcopy(before)
        after[0]["payload"] += b"x"
        with self.assertRaisesRegex(ValueError, "untouched compressed"):
            o.compare_chunks(before, after)
        with self.assertRaisesRegex(ValueError, "chunk set"):
            o.compare_chunks(before, before[:-1])

    def test_level_loss_refuses_but_clock_is_allowed(self):
        before = o.read_level(self.world)
        after = copy.deepcopy(before)
        o.put(o.n.child(after, "Data"), "LastPlayed", o.n.Long(1))
        o.compare_level(before, after)
        o.put(o.n.path(after, "Data.Player"), "Pos",
              o.n.List(o.n.TAG_DOUBLE, [o.n.Double(0)] * 3))
        with self.assertRaisesRegex(ValueError, "Player.Pos"):
            o.compare_level(before, after)

    def test_private_output_cannot_be_in_checkout(self):
        for path in (ROOT, ROOT / "tests/personal.json", ROOT / "build-verify/private.json"):
            with self.assertRaisesRegex(ValueError, "outside checkout"):
                o.outside_repo(path)

    def test_inventory_order_is_semantic_but_stack_values_are_exact(self):
        a = o.n.List(o.n.TAG_COMPOUND, [o.n.item_tag(0, 264, 2), o.n.item_tag(9, 3, 12)])
        b = o.n.List(o.n.TAG_COMPOUND, list(reversed(a.value)))
        self.assertEqual(o.inventory_slots(a), o.inventory_slots(b))
        b.value[0] = o.n.item_tag(9, 3, 11)
        self.assertNotEqual(o.inventory_slots(a), o.inventory_slots(b))

    def test_beta_rejects_new_tag_and_wrong_version(self):
        root = o.read_level(self.world)
        o.put(o.n.child(root, "Data"), "version", o.n.Int(19133))
        o.write_level(self.world, root)
        with self.assertRaisesRegex(ValueError, "19132"):
            o.beta_schema(self.world)

    def test_legacy_health_migration_keeps_exact_units(self):
        before = o.read_level(self.world)
        player = o.n.path(before, "Data.Player")
        player.value = [(key, value) for key, value in player.value if key != "CaveWiiHealth"]
        o.put(player, "Health", o.n.Short(120))
        after = copy.deepcopy(before)
        player = o.n.path(after, "Data.Player")
        o.put(player, "Health", o.n.Short(15))
        o.put(player, "CaveWiiHealth", o.n.Short(120))
        o.compare_level_roundtrip(before, after)
        o.put(player, "CaveWiiHealth", o.n.Short(112))
        with self.assertRaisesRegex(ValueError, "Health"):
            o.compare_level_roundtrip(before, after)

        # The initial template predates generator provenance as well.
        for root in (before, after):
            data = o.n.child(root, "Data")
            data.value = [(k, v) for k, v in data.value if k != "CaveWiiGenerator"]
            player = o.n.path(root, "Data.Player")
            player.value = [(k, v) for k, v in player.value if k not in ("Sleeping", "SleepTimer")]
        o.put(o.n.path(after, "Data.Player"), "CaveWiiHealth", o.n.Short(120))
        o.compare_level_roundtrip(before, after)
        # A Beta-born compound checkpointed by an old CaveWii writer can
        # carry >20 internal units without a marker (documented migration).
        o.put(o.n.path(before, "Data.Player"), "Score", o.n.Int(0))
        o.put(o.n.path(after, "Data.Player"), "Score", o.n.Int(0))
        o.compare_level_roundtrip(before, after)


class RealWorldsGate(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="cw-oldsaves-discovery-")
        self.addCleanup(self.temp.cleanup)
        self.base = Path(self.temp.name).resolve()
        self.root = self.base / "inputs"
        self.root.mkdir()
        self.report = self.base / "private.json"
        env = mock.patch.dict(o.os.environ, {
            "CW_REAL_WORLDS_DIR": "", "CW_WII_SNAPSHOTS_DIR": "",
            "CW_OLDSAVES_RESULT": str(self.report),
        })
        env.start()
        self.addCleanup(env.stop)

    def run_corpus(self, variable):
        o.os.environ[variable] = str(self.root)
        output = io.StringIO()
        with redirect_stdout(output):
            result = o.real_worlds(Path("unused-native"))
        return result, output.getvalue(), json.loads(self.report.read_text())

    def test_unconfigured_corpus_still_skips(self):
        with redirect_stdout(io.StringIO()):
            self.assertEqual(o.real_worlds(Path("unused-native")), 77)
        self.assertFalse(self.report.exists())

    def test_private_output_without_is_relative_to(self):
        with mock.patch.object(Path, "is_relative_to", create=True,
                               side_effect=AssertionError("Python 3.9-only API used")):
            self.assertEqual(o.outside_repo(self.base), self.base)
            with self.assertRaisesRegex(ValueError, "outside checkout"):
                o.outside_repo(ROOT / "private.json")

    def test_configured_empty_corpus_fails(self):
        for variable in ("CW_REAL_WORLDS_DIR", "CW_WII_SNAPSHOTS_DIR"):
            with self.subTest(variable=variable), mock.patch.object(o, "native_run") as native:
                result, output, rows = self.run_corpus(variable)
                self.assertEqual(result, 1)
                self.assertIn("FAIL: no McRegion worlds checked", output)
                self.assertEqual(rows, [])
                native.assert_not_called()
                o.os.environ[variable] = ""

    def test_all_anvil_corpus_skips(self):
        world = self.root / "world"
        world.mkdir()
        (world / "level.dat").touch()
        (world / "region").mkdir()
        (world / "region/r.0.0.mca").touch()
        for variable in ("CW_REAL_WORLDS_DIR", "CW_WII_SNAPSHOTS_DIR"):
            with self.subTest(variable=variable), mock.patch.object(o, "native_run") as native:
                result, output, rows = self.run_corpus(variable)
                self.assertEqual(result, 77)
                self.assertIn("SKIP: all discovered worlds are Anvil", output)
                self.assertEqual([row["status"] for row in rows], ["SKIP"])
                self.assertIn("Anvil", rows[0]["cause"])
                native.assert_not_called()
                o.os.environ[variable] = ""

    def test_valid_world_takes_native_pass_path(self):
        layouts = (("CW_REAL_WORLDS_DIR", "."),
                   ("CW_REAL_WORLDS_DIR", "world"),
                   ("CW_REAL_WORLDS_DIR", "collection/world"),
                   ("CW_WII_SNAPSHOTS_DIR", "backup/card/world"))
        for index, (variable, layout) in enumerate(layouts):
            with self.subTest(variable=variable, layout=layout):
                self.root = self.base / f"inputs-{index}"
                source = self.root / layout
                o.make_fixture(source, "current")
                original_hash = o.tree_hash(source)

                # Native behavior is covered by the compiled matrix; here
                # isolate discovery, copy isolation and runner result handling.
                def fake_native(native, world, work):
                    self.assertNotEqual(world.resolve(), source.resolve())
                    return o.regions(world), "synthetic native state"

                with mock.patch.object(o, "native_run", side_effect=fake_native) as native, \
                        mock.patch.object(o, "check_player_state") as player:
                    result, output, rows = self.run_corpus(variable)
                self.assertEqual(result, 0, output)
                native.assert_called_once()
                player.assert_called_once()
                self.assertEqual(len(rows), 1)
                self.assertEqual(rows[0]["status"], "PASS")
                self.assertEqual(rows[0]["native_load"], "PASS")
                self.assertEqual(rows[0]["chunks"], 18)
                self.assertIn("1 McRegion worlds checked", output)
                self.assertEqual(original_hash, o.tree_hash(source))
                o.os.environ[variable] = ""

    def test_no_chunk_world_cannot_pass(self):
        o.make_fixture(self.root / "world", "current")
        with mock.patch.object(o, "native_run", return_value=([], "")), \
                mock.patch.object(o, "check_player_state"):
            result, output, rows = self.run_corpus("CW_REAL_WORLDS_DIR")
        self.assertEqual(result, 1, output)
        self.assertEqual(rows[0]["status"], "FAIL")
        self.assertIn("no McRegion chunks", rows[0]["cause"])

    def test_anvil_skip_does_not_mask_failed_world(self):
        anvil = self.root / "anvil"
        anvil.mkdir()
        (anvil / "level.dat").touch()
        (anvil / "r.0.0.mca").touch()
        broken = self.root / "broken"
        broken.mkdir()
        (broken / "level.dat").write_bytes(b"invalid gzip")
        result, output, rows = self.run_corpus("CW_REAL_WORLDS_DIR")
        self.assertEqual(result, 1, output)
        self.assertEqual(sorted(row["status"] for row in rows), ["FAIL", "SKIP"])


if __name__ == "__main__":
    unittest.main()
