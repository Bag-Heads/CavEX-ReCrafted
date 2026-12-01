"""No assets or rig access: exercise the PC capture -> Beta save bridge."""
import sys
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import make_world_fixture as fixture
from tutorial_world import worldgen_lib as wl


class WorldFixtureTest(unittest.TestCase):
    def test_reproducible_mcregion_and_spawn(self):
        from new_player_fixtures import corrupt_world, inventory, nbt_level, restore_fixture

        def capture(args, **kwargs):
            cx, cz = map(int, args[-2:])
            rows = [f"{cx},{cz},{x},{y},{z}\t{2 if y == 64 else 0}:0"
                    for x in range(16) for z in range(16) for y in range(128)]
            return mock.Mock(stdout="\n".join(rows))

        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            executable = root / "capture"
            executable.write_bytes(b"fake PC capture")
            with mock.patch.object(fixture.subprocess, "run", side_effect=capture):
                first = fixture.make_fixture(root / "first", executable)
                second = fixture.make_fixture(root / "second", executable)
            self.assertEqual(first["hashes"], second["hashes"])
            self.assertEqual(first["spawn"], [8, 65, 8])
            level = nbt_level(root / "first")
            self.assertEqual(level["RandomSeed"], 12345)
            self.assertEqual(level["CaveWiiGenerator"], 1)
            self.assertEqual(level["CaveWiiSaveVersion"], 5)
            count = 0
            for path in (root / "first/region").glob("*.mcr"):
                for tag, _ in wl.read_region(path.read_bytes()).values():
                    chunk = wl.child(tag, "Level")
                    self.assertEqual(len(wl.child(chunk, "Blocks").value), 32768)
                    count += 1
            self.assertEqual(count, 9)
            card = root / "card"
            card.mkdir()
            corrupt_world(card, root / "backup", "fixture-test", root / "first")
            restore_fixture(root / "backup", "fixture-test")
            self.assertEqual(inventory(card), {})

    def test_capture_requires_every_cell_once_in_order(self):
        rows = ["# capture"]
        for x in range(16):
            for z in range(16):
                for y in range(128):
                    rows.append(f"0,0,{x},{y},{z}\t{2 if y == 64 else 0}:0")
        chunk = fixture.parse_chunk("\n".join(rows), 0, 0)
        self.assertEqual(chunk.blocks[wl.idx(8, 64, 8)], 2)
        for bad in (rows[:-1], rows + [rows[-1]], rows[:1] + rows[2:]):
            with self.assertRaises(ValueError):
                fixture.parse_chunk("\n".join(bad), 0, 0)

    def test_existing_destination_is_never_overwritten(self):
        with TemporaryDirectory() as tmp:
            dest = Path(tmp) / "world"
            dest.mkdir()
            (dest / "keep").write_bytes(b"original")
            with self.assertRaises(FileExistsError):
                fixture.make_fixture(dest, Path("missing-capture"))
            self.assertEqual((dest / "keep").read_bytes(), b"original")


if __name__ == "__main__":
    unittest.main()
