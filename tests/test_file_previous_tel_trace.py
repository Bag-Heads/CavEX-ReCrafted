"""Offline TRACEKEEP regression; --repo-root selects an unmodified RED tree."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
# Verbatim J/wii/b15_ps/failed_boot_tel_trace.txt and J/wii/B15-RESULT.md.
FAILED = (b"run=b15_ps_s1205 reason=1 errno=-128 net_send=-128 syscall_errno=0 "
          b"queued=0 partial_unknown=1 pending=1 kind=tps_summary length=455 stalls=0 "
          b"frame_counter=93701 tick=1580 OSGetTime=51490082232093143 "
          b"mem2_free_kb=1371 last3=[823,1,-128]\n")
HEARTBEAT = (b"run=b15_hb_s1101 reason=2 errno=0 net_send=0 syscall_errno=0 "
             b"queued=0 partial_unknown=0 pending=0 kind= length=0 stalls=0 "
             b"frame_counter=5875 tick=101 OSGetTime=51489974295920823 "
             b"mem2_free_kb=1371 last3=[1,140,1]\n")


class TraceKeepTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.runs = Path(self.temp.name)
        self.current = self.runs / 'newrun'
        self.current.mkdir()
        self.trace = self.current / 'previous_cw_tel_trace.txt'
        self.trace.write_bytes(FAILED)

    def run_dir(self, name='b15_ps', run_id='b15_ps_s1205', result='FAIL'):
        directory = self.runs / name
        directory.mkdir(exist_ok=True)
        (directory / (result + '.json')).write_text(
            json.dumps({'run_id': run_id, 'profile': 'perf_stress_5m'}),
            encoding='utf-8')
        return directory

    def invoke(self, expected, data=FAILED):
        result = subprocess.run(
            [sys.executable, '-I', str(ROOT / 'tools/file_previous_tel_trace.py'),
             '--trace', str(self.trace), '--runs-root', str(self.runs),
             '--current-out', str(self.current)],
            capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, '')
        self.assertEqual(len(result.stdout.splitlines()), 1, result.stdout)
        self.assertIn(expected, result.stdout)
        if data is not None:
            self.assertIn('sha256=' + hashlib.sha256(data).hexdigest(), result.stdout)
        return result.stdout

    def test_match_copied(self):
        previous = self.run_dir()
        self.invoke('copied')
        self.assertEqual((previous / 'failed_boot_tel_trace.txt').read_bytes(), FAILED)
        self.assertEqual(self.trace.read_bytes(), FAILED)

    def test_pass_match_copied(self):
        previous = self.run_dir('b15_hb', 'b15_hb_s1101', 'PASS')
        self.trace.write_bytes(HEARTBEAT)
        self.invoke('copied', HEARTBEAT)
        self.assertEqual((previous / 'pass_boot_tel_trace.txt').read_bytes(), HEARTBEAT)

    def test_pass_only_preserves_original_and_suffix(self):
        previous = self.run_dir(result='PASS')
        dest = previous / 'pass_boot_tel_trace.txt'
        self.invoke('copied')
        self.assertEqual(dest.read_bytes(), FAILED)
        stamp = dest.stat().st_mtime_ns
        self.invoke('noop')
        self.assertEqual(dest.stat().st_mtime_ns, stamp)
        dest.write_bytes(HEARTBEAT)
        suffix = previous / ('pass_boot_tel_trace.' + hashlib.sha256(FAILED).hexdigest()[:8] + '.txt')
        self.invoke('copied')
        self.assertEqual(suffix.read_bytes(), FAILED)
        stamp = suffix.stat().st_mtime_ns
        self.invoke('noop')
        self.assertEqual(suffix.stat().st_mtime_ns, stamp)
        suffix.write_bytes(b'existing evidence')
        self.invoke('warning')
        self.assertEqual(suffix.read_bytes(), b'existing evidence')
        self.assertEqual(dest.read_bytes(), HEARTBEAT)
        self.assertFalse((previous / 'failed_boot_tel_trace.txt').exists())

    def test_fail_result_takes_precedence(self):
        previous = self.run_dir()
        self.run_dir(result='PASS')
        self.invoke('copied')
        self.assertEqual((previous / 'failed_boot_tel_trace.txt').read_bytes(), FAILED)
        self.assertFalse((previous / 'pass_boot_tel_trace.txt').exists())
        # Even when only PASS matches, a directory holding FAIL counts as failed.
        self.run_dir(run_id='other', result='FAIL')
        self.invoke('noop')
        self.assertEqual((previous / 'failed_boot_tel_trace.txt').read_bytes(), FAILED)
        self.assertFalse((previous / 'pass_boot_tel_trace.txt').exists())

    def test_identical_noop(self):
        previous = self.run_dir()
        dest = previous / 'failed_boot_tel_trace.txt'
        dest.write_bytes(FAILED)
        stamp = dest.stat().st_mtime_ns
        self.invoke('noop')
        self.assertEqual(dest.stat().st_mtime_ns, stamp)
        self.assertEqual(len(list(previous.glob('failed_boot_tel_trace*'))), 1)

    def test_different_preserves_original_and_repeated_suffix(self):
        previous = self.run_dir()
        dest = previous / 'failed_boot_tel_trace.txt'
        dest.write_bytes(HEARTBEAT)
        suffix = previous / ('failed_boot_tel_trace.' + hashlib.sha256(FAILED).hexdigest()[:8] + '.txt')
        self.invoke('copied')
        self.assertEqual(suffix.read_bytes(), FAILED)
        stamp = suffix.stat().st_mtime_ns
        self.invoke('noop')
        self.assertEqual(suffix.stat().st_mtime_ns, stamp)
        self.assertEqual(dest.read_bytes(), HEARTBEAT)

    def test_suffix_collision_never_overwritten(self):
        previous = self.run_dir()
        dest = previous / 'failed_boot_tel_trace.txt'
        dest.write_bytes(HEARTBEAT)
        suffix = previous / ('failed_boot_tel_trace.' + hashlib.sha256(FAILED).hexdigest()[:8] + '.txt')
        suffix.write_bytes(b'existing evidence')
        self.invoke('warning')
        self.assertEqual(suffix.read_bytes(), b'existing evidence')
        self.assertEqual(dest.read_bytes(), HEARTBEAT)

    def test_no_match(self):
        self.run_dir(run_id='other')
        self.invoke('warning')
        self.assertEqual(list(self.runs.rglob('failed_boot_tel_trace*')), [])

    def test_two_matches(self):
        self.run_dir()
        self.run_dir('duplicate', result='PASS')
        self.invoke('warning')
        self.assertEqual(list(self.runs.rglob('failed_boot_tel_trace*')), [])

    def test_both_results_in_one_directory_count_once(self):
        previous = self.run_dir()
        self.run_dir(result='PASS')
        self.invoke('copied')
        self.assertEqual((previous / 'failed_boot_tel_trace.txt').read_bytes(), FAILED)

    def test_current_out_excluded(self):
        self.run_dir('newrun')
        self.current = self.current / '.'
        self.invoke('warning')
        self.assertEqual(list(self.runs.rglob('failed_boot_tel_trace*')), [])

    def test_current_also_counts_toward_ambiguity(self):
        self.run_dir()
        self.run_dir('newrun')
        self.invoke('warning')
        self.assertEqual(list(self.runs.rglob('failed_boot_tel_trace*')), [])

    def test_missing_run_token(self):
        self.run_dir()
        data = b'previous_run=b15_ps_s1205 reason=1\n'
        self.trace.write_bytes(data)
        self.invoke('warning', data)
        self.assertEqual(list(self.runs.rglob('failed_boot_tel_trace*')), [])

    def test_first_run_token_only(self):
        previous = self.run_dir('b15_hb', 'b15_hb_s1101', 'PASS')
        other = self.run_dir()
        self.trace.write_bytes(HEARTBEAT + FAILED)
        self.invoke('copied', HEARTBEAT + FAILED)
        self.assertEqual((previous / 'pass_boot_tel_trace.txt').read_bytes(), HEARTBEAT + FAILED)
        self.assertFalse((other / 'failed_boot_tel_trace.txt').exists())

    def test_unreadable_trace(self):
        self.trace.unlink()
        self.trace.mkdir()  # Portable read failure, including privileged test users.
        self.invoke('warning', None)

    def test_missing_trace(self):
        self.trace.unlink()
        self.invoke('warning', None)

    def test_nested_result_is_not_a_match(self):
        previous = self.run_dir()
        (previous / 'FAIL.json').unlink()
        nested = previous / 'nested'
        nested.mkdir()
        (nested / 'FAIL.json').write_text('{"run_id": "b15_ps_s1205"}')
        self.invoke('warning')
        self.assertEqual(list(self.runs.rglob('failed_boot_tel_trace*')), [])

    def test_malformed_result_warns(self):
        previous = self.run_dir()
        (previous / 'FAIL.json').write_text('{')
        self.invoke('warning')
        self.assertEqual(list(self.runs.rglob('failed_boot_tel_trace*')), [])

    def test_stage_call_after_successful_fetch(self):
        script = (ROOT / 'tools/run_staged_wii_hardware.ps1').read_text(encoding='utf-8')
        body = script.split('function Collect-StageMailbox {', 1)[1].split('\nif($SkipStageMailboxFetch)', 1)[0]
        fetch = body.index('@fetchArgs')
        call = body.index('tools\\file_previous_tel_trace.py')
        self.assertLess(fetch, body.index('if($LASTEXITCODE -ne 0)', fetch))
        self.assertLess(body.index('throw "fetch_wii_stage_file.ps1 failed', fetch), call)
        self.assertLess(call, body.index('$fetched++'))
        self.assertIn('if((Split-Path -Leaf $outFile) -eq "previous_cw_tel_trace.txt")', body[fetch:call])
        self.assertIn('$tracePython = if($Python) { $Python } else { (Get-Command python -ErrorAction Stop).Source }', body)
        self.assertIn('--trace $outFile --runs-root (Split-Path -Parent $OutRoot) --current-out $OutRoot', body)
        self.assertIn('catch {', body[call:])


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--repo-root', type=Path, default=ROOT)
    args, remaining = parser.parse_known_args()
    ROOT = args.repo_root.resolve()
    unittest.main(argv=[sys.argv[0]] + remaining)
