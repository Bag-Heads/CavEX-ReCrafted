"""Offline helper memory admission must fail closed before spawning."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import soak_process as process


class ResourceTests(unittest.TestCase):
    def test_wide_capture_requires_measured_baseline(self):
        with patch.object(process, 'available_memory', return_value=8*1024**3):
            with self.assertRaisesRegex(ValueError, 'baseline'):
                process.resource_preflight(8192)
            baseline = dict(exit=0, resident_high_water=3468, resident_budget=4096,
                            peak_rss=1024**3, peak_private=1024**3)
            receipt = process.resource_preflight(8192, baseline)
            self.assertGreater(receipt['projected_child_bytes'], 2*1024**3)
            with self.assertRaisesRegex(ValueError, '8192-budget'):
                process.resource_preflight(16384, baseline)

    def test_insufficient_headroom_never_spawns(self):
        with tempfile.TemporaryDirectory() as directory:
            with patch.object(process, 'available_memory', return_value=process.HEADROOM-1), \
                 patch.object(process.subprocess, 'Popen') as spawn:
                with self.assertRaisesRegex(ValueError, 'headroom'):
                    process.run_helper(['unused'], Path(directory)/'resource.json')
                spawn.assert_not_called()

    def test_only_owned_child_terminated_on_low_memory(self):
        from unittest.mock import Mock
        child = Mock(pid=123)
        child.poll.side_effect = [None, None]
        child.returncode = -15
        with tempfile.TemporaryDirectory() as directory:
            receipt = Path(directory)/'resource.json'
            with patch.object(process, 'available_memory', side_effect=[8*1024**3, process.HEADROOM-1]), \
                 patch.object(process, 'child_memory', return_value=dict(peak_rss=123, peak_private=456)), \
                 patch.object(process.subprocess, 'Popen', return_value=child):
                with self.assertRaisesRegex(ValueError, 'stopped'):
                    process.run_helper(['owned'], receipt)
            child.terminate.assert_called_once_with()
            child.wait.assert_called_once_with(timeout=30)
            self.assertIn('headroom', json.loads(receipt.read_text())['cause'])


if __name__ == '__main__':
    unittest.main()
