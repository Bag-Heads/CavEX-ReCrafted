"""Exercise the observer's actual CLI directory selection with a tiny writer."""
import argparse
import ast
import contextlib
import io
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
from unittest.mock import patch


OBSERVER = Path(__file__).parent / 'oracle/lighting/g9_option_b/compare/run_observer.py'


class ObserverCleanup(unittest.TestCase):
    def check_run(self, explicit, failure):
        # Execute the unchanged __main__ block, substituting only the expensive
        # comparison function. The baseline runs this same harness before fixing.
        tree = ast.parse(OBSERVER.read_text(encoding='utf-8'))
        entry = [node for node in tree.body if isinstance(node, ast.If)
                 and ast.unparse(node.test) == "__name__ == '__main__'"]
        self.assertEqual(len(entry), 1)
        code = compile(ast.Module(body=entry, type_ignores=[]), str(OBSERVER), 'exec')
        with tempfile.TemporaryDirectory(prefix='observer-cleanup-test-') as sandbox:
            root = Path(sandbox).resolve()
            checkout = root / 'checkout'
            script = checkout / 'tests/oracle/lighting/g9_option_b/compare/run_observer.py'
            temp_root = root / 'system-temp'
            temp_root.mkdir()
            evidence = root / 'kept-evidence'
            argv = [str(script), str(root / 'stub-binary')]
            if explicit:
                argv += ['--out', str(evidence)]
            visited = []

            def stub_run(binary, out):
                visited.append(out)
                out.mkdir(parents=True, exist_ok=True)
                (out / 'capture.bin').write_bytes(b'capture')
                if failure:
                    raise RuntimeError('injected comparison failure')

            namespace = dict(__name__='__main__', __doc__='test',
                             __file__=str(script), argparse=argparse, Path=Path,
                             tempfile=tempfile, shutil=shutil, run=stub_run)
            output = io.StringIO()
            with patch.object(sys, 'argv', argv), patch.object(tempfile, 'tempdir', str(temp_root)), \
                    contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
                if failure:
                    with self.assertRaisesRegex(RuntimeError, 'injected comparison failure'):
                        exec(code, namespace)
                else:
                    exec(code, namespace)
            self.assertEqual(len(visited), 1)
            legacy = checkout / 'tmp/jobs/g9b/test-runs'
            self.assertEqual(list(legacy.glob('*')), [], 'checkout capture directory leaked')
            if explicit:
                self.assertEqual(list(temp_root.iterdir()), [], 'system temp capture directory leaked')
                self.assertEqual(visited[0], evidence)
                self.assertEqual((evidence / 'capture.bin').read_bytes(), b'capture')
            elif failure:
                # A failed comparison keeps its capture so the cause can be read.
                self.assertEqual(visited[0].parent, temp_root)
                self.assertEqual(list(temp_root.iterdir()), [visited[0]])
                self.assertEqual((visited[0] / 'capture.bin').read_bytes(), b'capture')
                kept = [line for line in output.getvalue().splitlines()
                        if line.startswith('Evidence kept:')]
                self.assertEqual(len(kept), 1, output.getvalue())
                self.assertEqual(Path(kept[0][len('Evidence kept:'):].strip()).resolve(),
                                 visited[0].resolve())
            else:
                self.assertEqual(list(temp_root.iterdir()), [], 'system temp capture directory leaked')
                self.assertEqual(visited[0].parent, temp_root)
                self.assertFalse(visited[0].exists())
                self.assertNotIn('Evidence', output.getvalue())

    def test_default_success(self):
        self.check_run(explicit=False, failure=False)

    def test_default_failure(self):
        self.check_run(explicit=False, failure=True)

    def test_explicit_success(self):
        self.check_run(explicit=True, failure=False)

    def test_explicit_failure(self):
        self.check_run(explicit=True, failure=True)


if __name__ == '__main__':
    if len(sys.argv) == 3 and sys.argv[1] == '--observer':
        OBSERVER = Path(sys.argv[2])
        del sys.argv[1:]
    unittest.main(verbosity=2)
