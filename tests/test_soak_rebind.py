"""Standalone host-tool controls: python tests/test_soak_rebind.py."""
import copy
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/'tools'))
import soak_rebind_proof as proof


class RebindTests(unittest.TestCase):
    def test_identical_motion(self):
        rows = [{'event': 'sample', 'position': [1.0, 2.0], 'health': 20}]
        self.assertEqual(proof.compare(rows, copy.deepcopy(rows)), 1)

    def test_real_motion_divergence(self):
        old = [{'event': 'sample', 'position': [1.0, 2.0]}]
        new = [{'event': 'sample', 'position': [1.000001, 2.0]}]
        with self.assertRaisesRegex(ValueError, 'first_divergence'):
            proof.compare(old, new)

    def test_same_terminal_different_handoff_sample(self):
        terminal = {'event': 's3_handoff_result', 'status': 'HANDOFF_PASS'}
        old = [{'event': 's3_route_sample', 'host': [1, 2, 3]}, terminal]
        new = [{'event': 's3_route_sample', 'host': [2, 2, 3]}, terminal]
        with self.assertRaisesRegex(ValueError, 'first_divergence'):
            proof.compare(old, new)

    def test_handoff_sample_is_wired_into_full_comparison(self):
        terminal = {'event': 's3_handoff_result', 'status': 'HANDOFF_PASS'}

        def stream(path):
            path = Path(path)
            if path == Path('fresh/s3-handoff/native.log'):
                return [{'event': 's3_route_sample', 'host': [2, 2, 3]}, terminal]
            if path == proof.FROZEN/'s3-42/r5-s3-handoff-run14/native.log':
                return [{'event': 's3_route_sample', 'host': [1, 2, 3]}, terminal]
            return [{'event': 'generated_walk_sample', 'x': 1}]

        with patch.object(proof, 'events', side_effect=stream):
            with self.assertRaisesRegex(ValueError, 'first_divergence'):
                proof.check_motion('fresh')

    def test_missing_extra_or_empty_events(self):
        row = {'event': 'sample'}
        for old, new in (([row], []), ([row], [row, row]), ([], [])):
            with self.subTest(old=old, new=new), self.assertRaises(ValueError):
                proof.compare(old, new)

    def test_source_change_alone_needs_fresh_replay(self):
        receipt = dict(schema='CWSOAK_REBIND1', status='PASS',
                       source_files={'physics.c': 'old'}, source_digest='old')
        with patch.object(proof, 'read', return_value=receipt), \
             patch.object(proof, 'source_set', return_value=({'physics.c': 'new'}, 'new')):
            with self.assertRaisesRegex(ValueError, 'current source lacks'):
                proof.require_current('unused')

    def test_failed_proof_refuses(self):
        with patch.object(proof, 'read', return_value={'schema': 'CWSOAK_REBIND1', 'status': 'FAIL'}):
            with self.assertRaisesRegex(ValueError, 'successful fresh'):
                proof.require_current('unused')

    def test_changed_frozen_manifest_refuses(self):
        with tempfile.TemporaryDirectory() as temp:
            frozen = Path(temp)
            (frozen/'s1-42').mkdir()
            (frozen/'s1-42/manifest.json').write_text('{}')
            with patch.object(proof, 'FROZEN', frozen):
                with self.assertRaisesRegex(ValueError, 'immutable manifest changed'):
                    proof.frozen_inputs()

    def test_changed_evidence_refuses(self):
        receipt = dict(schema='CWSOAK_REBIND1', status='PASS', source_files={}, source_digest='same',
                       frozen_inputs={}, evidence={'actor.log': 'old'})
        with patch.object(proof, 'read', return_value=receipt), \
             patch.object(proof, 'source_set', return_value=({}, 'same')), \
             patch.object(proof, 'frozen_inputs', return_value={}), \
             patch.object(proof, 'sha', return_value='changed'):
            with self.assertRaisesRegex(ValueError, 'rebind evidence changed'):
                proof.require_current('unused')


if __name__ == '__main__':
    unittest.main()
