"""Raw native output refusal regression. Run after building dump_soak_terrain.

No compiler, rig or network use; each admitted probe generates one PC chunk.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

BINARY = None


class TerrainOutputTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if BINARY is None:
            raise unittest.SkipTest('run with --bin pointing to a fresh dump_soak_terrain')

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='cw-terrain-output-')
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)

    def refuses(self, binary, manifest):
        result = subprocess.run(
            [str(BINARY), '42', 'overworld', '0', '0', '0', '0',
             str(binary), str(manifest), str(self.root / 'world')],
            text=True, capture_output=True, timeout=40)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_identical_names_refused(self):
        path = self.root / 'capture.bin'
        self.refuses(path, path)
        self.assertFalse(path.exists())

    def test_relative_alias_names_refused(self):
        path = self.root / 'capture.bin'
        sub = self.root / 'sub'
        sub.mkdir()
        self.refuses(path, sub / '..' / 'capture.bin')
        self.assertFalse(path.exists())

    @unittest.skipUnless(os.name == 'nt', 'Windows case alias regression')
    def test_new_windows_case_alias_names_refused(self):
        lower = self.root / 'capture.bin'
        upper = self.root / 'CAPTURE.BIN'
        self.refuses(lower, upper)
        self.assertFalse(lower.exists())
        self.assertFalse(upper.exists())

    def test_prior_binary_and_manifest_bytes_preserved(self):
        binary = self.root / 'capture.bin'
        manifest = self.root / 'capture.json'
        binary.write_bytes(b'prior binary: never truncate\0\xff')
        manifest.write_bytes(b'prior manifest: never truncate')
        self.refuses(binary, manifest)
        self.assertEqual(binary.read_bytes(), b'prior binary: never truncate\0\xff')
        self.assertEqual(manifest.read_bytes(), b'prior manifest: never truncate')

    def test_prior_manifest_blocks_new_binary(self):
        binary = self.root / 'capture.bin'
        manifest = self.root / 'capture.json'
        manifest.write_bytes(b'foreign manifest')
        self.refuses(binary, manifest)
        self.assertFalse(binary.exists())
        self.assertEqual(manifest.read_bytes(), b'foreign manifest')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--bin', required=True, type=Path)
    args, remaining = parser.parse_known_args()
    BINARY = args.bin.resolve(strict=True)
    unittest.main(argv=[__file__] + remaining)
