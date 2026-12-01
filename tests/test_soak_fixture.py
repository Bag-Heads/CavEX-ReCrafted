"""Offline native fixture admission and optional production round-trip proof.

Default tests never open a world. For the explicit natural start selected by
the route diagnostic, add --fixture-start X Y Z --seed 12345 --source-sha HASH.
The optional proof creates a fixture, clones it, persists a capture in the
clone, and checks that the source fixture remains byte-identical.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


parser = argparse.ArgumentParser()
parser.add_argument("--bin", required=True, type=Path)
parser.add_argument("--fixture-start", nargs=3, type=int)
parser.add_argument("--seed", type=int, default=12345)
parser.add_argument("--rng-seed", type=int, default=1592593421)
parser.add_argument("--source-sha")
args, remaining = parser.parse_known_args()
args.bin = args.bin.resolve()


def hashes(path):
    return {str(p.relative_to(path)): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in sorted(path.rglob("*")) if p.is_file()}


class FixtureAdmission(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="cw_soak_fixture_")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)

    def run_helper(self, *argv):
        return subprocess.run([str(args.bin), *map(str, argv)], cwd=self.root,
                              capture_output=True, text=True, timeout=120)

    def test_budget_refused_before_outputs(self):
        for budget in ("-1", "0", "16385", "9223372036854775808", "2x"):
            with self.subTest(budget=budget):
                result = self.run_helper("--resident-budget", budget, "--survey",
                                         12345, 64, 64, "forbidden.json")
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertFalse((self.root / "forbidden.json").exists())

    def test_missing_and_duplicate_budget(self):
        for argv in (("--resident-budget",),
                     ("--resident-budget", "8192", "--resident-budget", "4096",
                      "--survey", "42", "64", "64", "forbidden.json")):
            with self.subTest(argv=argv):
                self.assertEqual(self.run_helper(*argv).returncode, 2)
                self.assertFalse((self.root / "forbidden.json").exists())

    def test_capture_requires_owned_marker_without_mutation(self):
        clone = self.root / "clone"
        clone.mkdir()
        (clone / "sentinel").write_bytes(b"immutable existing input")
        before = hashes(clone)
        result = self.run_helper("--capture-save", clone, 12345, "overworld",
                                 0, 0, 0, 0, "capture.bin", "capture.json")
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(hashes(clone), before)
        self.assertFalse((self.root / "capture.bin").exists())
        self.assertFalse((self.root / "capture.json").exists())

    def test_wrong_marker_binding_and_trailing_data(self):
        clone = self.root / "clone"
        clone.mkdir()
        for marker in (b"", b"CWSOAK_OWNED_CLONE 1 42 " + b"0" * 64 + b"\n",
                       b"CWSOAK_OWNED_CLONE 1 12345 " + b"0" * 64 + b"\nEXTRA",
                       b"CWSOAK_OWNED_CLONE 1 9223372036854775808\n"):
            with self.subTest(marker=marker):
                (clone / "CWSOAK_OWNED_CLONE").write_bytes(marker)
                before = hashes(clone)
                result = self.run_helper("--capture-save", clone, 12345, 0,
                                         0, 0, 0, 0, "capture.bin", "capture.json")
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertEqual(hashes(clone), before)

    def test_invalid_capture_bounds_and_seed(self):
        for seed, bounds in (("9223372036854775808", (0, 0, 0, 0)),
                             ("12345", (1, 0, 0, 0)),
                             ("12345", (0, 0, 10000, 10000)),
                             ("12345", ("999999999999999999999", 0, 0, 0))):
            with self.subTest(seed=seed, bounds=bounds):
                result = self.run_helper("--capture-save", "missing-clone", seed,
                                         0, *bounds, "capture.bin", "capture.json")
                self.assertEqual(result.returncode, 2)
                self.assertFalse((self.root / "capture.bin").exists())

    def test_fixture_existing_directory_preserved(self):
        world = self.root / "world"
        world.mkdir()
        (world / "sentinel").write_bytes(b"existing world")
        before = hashes(world)
        result = self.run_helper("--fixture", 12345, 0, 64, 0, 1, world, "receipt.json")
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(hashes(world), before)
        self.assertFalse((self.root / "receipt.json").exists())

    def test_fixture_existing_receipt_preserved(self):
        receipt = self.root / "receipt.json"
        receipt.write_bytes(b"prior receipt")
        result = self.run_helper("--fixture", 12345, 0, 64, 0, 1, "world", receipt)
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(receipt.read_bytes(), b"prior receipt")
        self.assertFalse((self.root / "world").exists())

    def test_fixture_coordinate_and_rng_overflow(self):
        for point, rng in (((0, 0, 0), "1"), ((0, 124, 0), "1"),
                           ((30000001, 64, 0), "1"),
                           ((0, 64, 0), "9223372036854775808")):
            with self.subTest(point=point, rng=rng):
                result = self.run_helper("--fixture", 12345, *point, rng,
                                         "world", "receipt.json")
                self.assertEqual(result.returncode, 2)
                self.assertFalse((self.root / "world").exists())

    @unittest.skipUnless(args.fixture_start and args.source_sha,
                         "explicit verified natural start/source digest required")
    def test_production_fixture_clone_capture_roundtrip(self):
        x, y, z = args.fixture_start
        world = self.root / "fixture"
        receipt = self.root / "fixture.json"
        result = self.run_helper("--fixture", args.seed, x, y, z, args.rng_seed,
                                 world, receipt)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        plan = json.loads(receipt.read_bytes())
        self.assertEqual(plan["seal"], "UNSEALED")
        self.assertTrue(plan["save_payloads_persisted"])
        self.assertEqual(plan["generator_source_sha256"], args.source_sha)
        self.assertEqual([a["dimension"] for a in plan["initial_actors"]], [0, 0])
        self.assertEqual(plan["initial_actors"][0]["pose"], plan["initial_actors"][1]["pose"])
        self.assertFalse(plan["ordinary_physics_replay"])
        for leg in ("host_outbound", "host_return", "guest_outbound"):
            self.assertTrue(plan[leg]["find_rng_unchanged"])
        before = hashes(world)
        clone = self.root / "owned-clone"
        shutil.copytree(world, clone)
        (clone / "CWSOAK_OWNED_CLONE").write_bytes(
            f"CWSOAK_OWNED_CLONE 1 {args.seed} {args.source_sha}\n".encode("ascii"))
        result = self.run_helper("--capture-save", clone, args.seed, 0,
                                 x // 16, z // 16, x // 16, z // 16,
                                 "capture.bin", "capture.json")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        capture = json.loads((self.root / "capture.json").read_bytes())
        self.assertTrue(capture["save_payloads_persisted"])
        self.assertGreater(capture["roundtrip_chunks"], 0)
        self.assertEqual(hashes(world), before)


if __name__ == "__main__":
    unittest.main(argv=[__file__, *remaining])
