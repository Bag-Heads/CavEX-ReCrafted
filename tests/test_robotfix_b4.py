"""B4 regressions use retained inputs; no console, card, or power operations.

Run with Python directly. CW_ROBOT_LOGDIR retains each subprocess transcript.
Argument generation executes the original stager's AST extent and preflight,
not a translation of its logic. Device/DOL and game parser checks are separate.
"""
import contextlib
import ast
import ctypes
import gzip
import hashlib
import io
import ipaddress
import json
import os
import re
from pathlib import Path
import shutil
import socket
import struct
import threading
import traceback
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
FIX = ROOT / 'tests/fixtures/robotfix_b4'
sys.path.insert(0, str(ROOT / 'tools'))
import wii_telemetry_server as tel
import rebind_soak_routes as rebind
import new_player_fixtures as fixtures
sys.path.insert(0, str(ROOT/'tests/support'))
from robotfix_stage import StagePeer

PS = shutil.which('powershell') or shutil.which('pwsh')


def quote(value):
    return "'" + str(value).replace("'", "''") + "'"


def retain(name, text):
    print(text)
    if os.environ.get('CW_ROBOT_LOGDIR'):
        directory = Path(os.environ['CW_ROBOT_LOGDIR'])
        directory.mkdir(parents=True, exist_ok=True)
        (directory / (name + '.log')).write_text(text, encoding='utf-8')


class B4Tests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='robotfix-b4-')
        self.addCleanup(self.temp.cleanup)
        self.out = Path(self.temp.name)

    def ps(self, code, name):
        if not PS:
            self.skipTest('PowerShell is required for the actual stager preflight')
        path = self.out / (name + '.ps1')
        path.write_text("$ErrorActionPreference='Stop'\n" + code, encoding='utf-8-sig')
        env = os.environ.copy()
        # No verifier auto-build, including when another agent owns the lease.
        env.setdefault('CW_LAUNCH_PLAN_VERIFIER', str(ROOT / ('build-focus/verify_wii_launch_plan.exe'
                       if os.name == 'nt' else 'build-focus/verify_wii_launch_plan')))
        r = subprocess.run([PS, '-NoProfile', '-NonInteractive', '-ExecutionPolicy',
                            'Bypass', '-File', str(path)], cwd=ROOT, env=env,
                           text=True, capture_output=True, timeout=90)
        retain(name, r.stdout + r.stderr)
        return r

    def args_case(self, name, values):
        dol = self.launch_probe()
        values.update(DolPath=str(dol), Netmask='255.255.252.0')
        inputs = self.out / 'inputs.json'
        inputs.write_text(json.dumps(values))
        code = f"""
$RepoRoot={quote(ROOT)}
$script=Join-Path $RepoRoot 'tools/stage_wii_dol.ps1'
$tokens=$null; $errors=$null
$ast=[Management.Automation.Language.Parser]::ParseFile($script,[ref]$tokens,[ref]$errors)
if($errors.Count) {{ throw $errors[0] }}
foreach($p in $ast.ParamBlock.Parameters) {{
 if($p.DefaultValue) {{ Set-Variable $p.Name.VariablePath.UserPath $p.DefaultValue.SafeGetValue() }}
}}
foreach($f in $ast.FindAll({{param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst]}},$false)) {{
 . ([scriptblock]::Create($f.Extent.Text))
}}
. (Join-Path $RepoRoot 'tools/soak_options.ps1')
. (Join-Path $RepoRoot 'tools/new_player_card_step.ps1')
$v=Get-Content -Raw -LiteralPath {quote(inputs)} | ConvertFrom-Json
foreach($p in $v.PSObject.Properties) {{ Set-Variable $p.Name $p.Value }}
$soakRoutePlan=if($SoakMinutes) {{ [pscustomobject]@{{RemotePrefix='sd:/apps/cavex-recrafted/cw_soak_route'}} }} else {{ $null }}
if($Profile -eq 'new_player_journey') {{ Assert-NpjJourneyOptions -Profile $Profile -Journey $Journey }}
$text=[IO.File]::ReadAllText($script)
$start=$text.IndexOf('$argBytes = $null')
$end=$text.IndexOf("`nif(`$ServiceDiagnostic)",$start)
if($start -lt 0 -or $end -lt $start) {{ throw 'argument generation extent missing' }}
try {{ . ([scriptblock]::Create($text.Substring($start,$end-$start))) }}
finally {{ if($argBytes) {{
 [IO.File]::WriteAllBytes({quote(self.out/'args.txt')},$argBytes)
 Write-Host ('ARGV=' + [Text.Encoding]::ASCII.GetString($argBytes))
}} }}
"""
        result = self.ps(code, name)
        raw = (self.out / 'args.txt').read_bytes() if (self.out / 'args.txt').exists() else None
        if raw is not None and os.environ.get('CW_ROBOT_LOGDIR'):
            (Path(os.environ['CW_ROBOT_LOGDIR']) / (name + '.args')).write_bytes(raw)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIsNotNone(raw, 'successful stager did not produce argument bytes')
        self.assertLessEqual(len(raw.split()) + 1, 32)
        original = FIX/'arguments'/(name+'.args')
        if original.exists():
            probe = os.environ.get('CW_ROBOT_HW_ARGS_PROBE') or str(ROOT/(
                'build-focus/test_hw_run_args_parse.exe' if os.name == 'nt'
                else 'build-focus/test_hw_run_args_parse'))
            compared = subprocess.run([probe, '--compare-b4-args', str(original), str(self.out/'args.txt')],
                                      text=True, capture_output=True, timeout=10)
            retain(name+'-equivalence', compared.stdout+compared.stderr)
            self.assertEqual(compared.returncode, 0, compared.stdout+compared.stderr)
            self.assertIn('PASS B4 full hw_run_config byte-identical', compared.stdout)
        return raw.decode().split()

    def launch_probe(self):
        # Optional local historical binary is digest-checked, never bundled.
        if os.environ.get('CW_ROBOT_B4_DOL'):
            path = Path(os.environ['CW_ROBOT_B4_DOL'])
            record = json.loads((FIX/'B4-BINARY.json').read_text())
            self.assertEqual(hashlib.sha256(path.read_bytes()).hexdigest(), record['sha256'])
            return path
        # Structural control based on test_stage_runprep.c's base_dol.
        # No executable instructions: this is NOT the B4 binary or Wii proof.
        # Actual B4 arguments still pass the production verifier and native
        # parser; no verifier, argv limit or parser check is bypassed.
        path = self.out/'structural-launch-probe.dol'
        if not path.exists():
            raw = bytearray(0x1100)
            for offset, value in ((0x00, 0x100), (0x48, 0x80004000),
                                  (0x90, 0x1000), (0xd8, 0x80006000),
                                  (0xdc, 0x2000), (0xe0, 0x80004020),
                                  (0x124, 0x5f617267)):
                struct.pack_into('>I', raw, offset, value)
            stamp = b'CaveWii (impl. B1.7.3) f175a89_11.07\0'
            raw[0x200:0x200+len(stamp)] = stamp
            path.write_bytes(raw)
        return path

    def soak(self, actor, tps=False):
        return self.args_case(f's{actor}-tps{int(tps)}', dict(
            Profile='split_anchor_6m' if actor == 2 else 'split_dims_6m',
            RunId=f'b4_s{actor}_s42', SoakMinutes=30, Seed='42', TpsCpu=tps,
            AutoloadName='PlannedSoak42' if actor == 2 else 'PlannedSoak42S3',
            Set=['experimental.local_splitscreen=1,game.difficulty=0,lod.high_detail_radius=2,lod.far_view_distance=6']))

    def test_s2_real_args(self):
        for tps in (False, True):
            with self.subTest(tps=tps):
                tokens = self.soak(2, tps)
                self.assertEqual(tokens.count('--cw-set'), 4)

    def test_s3_real_args(self):
        for tps in (False, True):
            with self.subTest(tps=tps):
                tokens = self.soak(3, tps)
                self.assertEqual(tokens[tokens.index('--cw-portal-remaining-ticks')+1], '2')

    def test_nondefault_port_and_anchor_preserved(self):
        tokens = self.args_case('nondefault-control', dict(Profile='heartbeat_selftest',
            RunId='b4_control', TelemetryPort=41000, AnchorSep=128))
        self.assertEqual(tokens[tokens.index('--cw-tel-port')+1], '41000')
        self.assertEqual(tokens[tokens.index('--cw-anchor-sep')+1], '128')

    def test_row7_journey(self):
        tokens = self.args_case('row7-journey', dict(Profile='new_player_journey',
            RunId='r7_remote_s12345', Seed='12345', Journey=[
                'jar=absent,world=open:NPJ_R7_remote_1107,play_seconds=60,expect_recovery=1']))
        self.assertIn('world=open:NPJ_R7_remote_1107', tokens)

    def test_direct_journey_forwarding(self):
        code = f"""
. {quote(ROOT/'tools/new_player_card_step.ps1')}
$Profile='new_player_journey'
$Journey=@('jar=absent,world=open:NPJ_R7_remote_1107,play_seconds=60,expect_recovery=1')
Assert-NpjJourneyOptions -Profile $Profile -Journey $Journey
$wiiloadArgs=@()
$tokens=$null; $errors=$null
$ast=[Management.Automation.Language.Parser]::ParseFile({quote(ROOT/'tools/run_wii_hardware.ps1')},[ref]$tokens,[ref]$errors)
$loop=$ast.FindAll({{param($n) $n -is [Management.Automation.Language.ForEachStatementAst] -and $n.Extent.Text.Contains('--cw-npj') -and $n.Extent.Text.Contains('$wiiloadArgs') -and $n.Condition.Extent.Text.Contains('$Journey')}},$true)
if($loop.Count -ne 1) {{ throw 'direct Journey serialization extent missing' }}
. ([scriptblock]::Create($loop[0].Extent.Text))
if(($wiiloadArgs -join '|') -cne '--cw-npj|jar=absent|--cw-npj|world=open:NPJ_R7_remote_1107|--cw-npj|play_seconds=60|--cw-npj|expect_recovery=1') {{ throw 'Journey arguments changed' }}
Write-Host ($wiiloadArgs -join '|')
"""
        result = self.ps(code, 'direct-journey')
        self.assertEqual(result.returncode, 0, result.stdout+result.stderr)

    def test_actions_moving_policy(self):
        rows = [json.loads(l) for l in gzip.decompress(
            (FIX/'b4_s4_actions/telemetry.ndjson.gz').read_bytes()).splitlines()]
        c = tel.Collector(tel._selftest_args(self.out, rows[0]['run_id'],
                                           'split_actions_6m', expected_build='f175a89_11.07',
                                           require_residency=True))
        log = io.StringIO()
        with contextlib.redirect_stdout(log):
            for row in rows:
                c.process(row)
            result = c.write_result()
        retain('actions-policy', log.getvalue() + json.dumps(c.residency_verdict(), indent=2))
        self.assertEqual(result, 0, c.fail_reason)
        self.assertEqual(c.residency_verdict()['required_legs'], ['host', 'guest'])

    def test_s3_loop_start(self):
        prefix = self.out/'planned'
        routes = []
        for actor in (0, 1):
            raw = (FIX/f's3-frozen/planned.p{actor}.route').read_bytes()
            head, body = raw.split(b'\n', 1)
            fields = head.split()
            fields[2] = b'f175a89_11.07'
            raw = b' '.join(fields)+b'\n'+body
            Path(str(prefix)+f'.p{actor}.route').write_bytes(raw)
            routes.append(raw)
        # Reproduce the B4 binder's exact companion encoding from its immutable
        # input manifest. The protected rebound artifact itself is unreadable;
        # no invented save records or simpler substitute route are admitted.
        files = json.loads((FIX/'s3-frozen/manifest.json').read_text())['world_files']
        world = f"CWSOAK_WORLD 1 f175a89_11.07 42 {'PlannedSoak42S3'.encode().hex()} 2 {len(files)}\n"
        world += ''.join(f'{actor} {hashlib.sha256(raw).hexdigest()}\n' for actor, raw in enumerate(routes))
        world += ''.join(f"{name.encode('ascii').hex()} {record['size']} {record['sha256']}\n"
                         for name, record in files.items())
        Path(str(prefix)+'.world').write_bytes(world.encode('ascii'))
        dol = self.launch_probe()
        code = f"""
. {quote(ROOT/'tools/soak_options.ps1')}
$p=Get-SoakRoutePlan -Profile split_dims_6m -Minutes 30 -Seed 42 -Prefix {quote(prefix)} -DolPath {quote(dol)} -AutoloadName PlannedSoak42S3 -RemotePrefix sd:/apps/cavex-recrafted/cw_soak_route
if($p.Files.Count -ne 3) {{ throw 'route bytes missing' }}
Write-Host 'PASS actual S3 frozen route body including LOOP_START'
"""
        r = self.ps(code, 's3-loop')
        self.assertEqual(r.returncode, 0, r.stdout+r.stderr)
        # Mutate the real trailer, never synthesize an easier route.
        path = Path(str(prefix)+'.p1.route')
        path.write_bytes(routes[1].rsplit(b'LOOP_START ', 1)[0] + b'LOOP_START 0\n')
        r = self.ps(code, 's3-invalid-loop')
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('waypoint count/trailing data mismatch', r.stderr)

    def test_rebind_hashes_selected_checkout(self):
        # Exercise the real shared hasher and proof wrapper, without builds.
        import soak_rebind_proof as proof
        sys.path.insert(0, str(proof.JOB/'alternate25-prep'))
        import build_parser25 as bp
        main, clone = self.out/'main', self.out/'clone'
        for repo in (main, clone):
            (repo/'source').mkdir(parents=True)
            (repo/'tools').mkdir()
            (repo/'source/example.c').write_text('int example;\n')
            (repo/'tools/soak_terrain.c').write_text('int terrain;\n')
        old_repo = bp.REPO
        old_env = os.environ.get('CAVEWII_SOAK_REPO')
        try:
            bp.REPO = main  # Reproduce the historical shared-helper default.
            os.environ['CAVEWII_SOAK_REPO'] = str(clone)
            before = proof.source_set()
            self.assertEqual(before, bp.source_set(clone))
            (main/'source/example.c').write_text('int changed_main;\n')
            self.assertEqual(before, proof.source_set())
            (clone/'source/example.c').write_text('int changed_clone;\n')
            self.assertNotEqual(before, proof.source_set())
        finally:
            bp.REPO = old_repo
            if old_env is None:
                os.environ.pop('CAVEWII_SOAK_REPO', None)
            else:
                os.environ['CAVEWII_SOAK_REPO'] = old_env

    def test_rebind_planner_uses_selected_checkout(self):
        clone = self.out/'clone'
        (clone/'tools').mkdir(parents=True)
        (clone/'source').mkdir()
        for path in (ROOT/'tools').glob('*.py'):
            shutil.copy2(path, clone/'tools'/path.name)
        shutil.copy2(ROOT/'tools/soak_terrain.c', clone/'tools/soak_terrain.c')
        (clone/'source/example.c').write_text('int selected_clone;\n')
        env = dict(os.environ, CAVEWII_SOAK_REPO=str(clone),
                   PYTHONPATH=str(ROOT/'tools'))
        for binder in ('soak_rebind_s12', 'soak_rebind_s3'):
            code = f'''
import {binder} as b
import soak_rebind_proof as proof
from pathlib import Path
import sys
assert Path(b.p.__file__).resolve() == b.REPO/'tools/plan_soak_route.py'
assert b.p.generator_digest(b.REPO) == proof.source_set()[1]
# Replay imports S3 after the planner; its path changes must also preserve
# checkout selection for later lazy imports (not just the cached planner).
sys.path.insert(0, str(b.JOB))
import r5_s1_prepare
import r5_s3_route
assert 'soak_distance' not in sys.modules
class Floor:
    dimension = 0
    def block(self, x, y, z):
        return 1 if y < 1 else 0
b.p.simulate_walk(Floor(), [(0, 1, 0), (1, 1, 0)], seconds=1)
tools = b.REPO/'tools'
invoking_tools = Path({str(ROOT/'tools')!r})
for name, module in list(sys.modules.items()):
    file = getattr(module, '__file__', None)
    if not file:
        continue
    path = Path(file).resolve()
    # Binder/validator intentionally run from the invoking checkout. Every
    # other loaded tools module, including transitive imports, must be local.
    if ((path.is_relative_to(tools) or path.is_relative_to(invoking_tools))
        and name not in ({binder!r}, 'soak_rebind_proof')):
        assert path.is_relative_to(tools), (name, str(path), str(tools))
print('PASS selected planner, lazy/transitive tools imports and proof agree')
'''
            result = subprocess.run([sys.executable, '-c', code], cwd=ROOT,
                                    env=env, text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stdout+result.stderr)

    def test_rebind_clone_build_cleanup(self):
        clone, helpers = self.out/'clone', self.out/'helpers'
        (clone/'tools').mkdir(parents=True)
        (helpers/'alternate25-prep').mkdir(parents=True)
        for path in (ROOT/'tools').glob('*.py'):
            shutil.copy2(path, clone/'tools'/path.name)
        for relative in ('r5_s1_prepare.py', 'alternate25-prep/build_parser25.py'):
            shutil.copy2(rebind.JOB/relative, helpers/relative)
        code = f'''
from pathlib import Path
import rebind_soak_routes as r
from unittest.mock import patch
import contextlib, io
r.REPO = Path({str(clone)!r})
r.JOB = Path({str(helpers)!r})
build = r.REPO/'build-verify'
# Existing clone build is reused, then removed on both success and failure.
for fail in (False, True):
    build.mkdir()
    (build/'retained.obj').write_bytes(b'old build')
    try:
        with r.clone_build():
            assert (build/'retained.obj').read_bytes() == b'old build'
            (build/'nested').mkdir()
            (build/'nested/new.obj').write_bytes(b'new build')
            if fail:
                raise RuntimeError('native phase failed')
    except RuntimeError as error:
        assert fail and str(error) == 'native phase failed'
    else:
        assert not fail
    assert not build.exists(), 'clone build folder survived replay'
    assert not (r.JOB.parent/'build.lock').exists(), 'shared lease survived cleanup'
# Every recursive deletion retains both leases, including the build token.
import r5_s1_prepare as prep
original_rmtree = prep.shutil.rmtree
deleted = []
def checked_rmtree(path, *args, **kwargs):
    assert (build/'build.lock/walkerfix-r5-s1-owner.txt').is_file()
    assert (r.JOB.parent/'build.lock/walkerfix-r5-s1-owner.txt').is_file()
    deleted.append(Path(path))
    return original_rmtree(path, *args, **kwargs)
output = io.StringIO()
with patch.object(prep.shutil, 'rmtree', checked_rmtree), contextlib.redirect_stdout(output):
    with r.clone_build():
        (build/'nested').mkdir()
        (build/'nested/new.obj').write_bytes(b'new build')
assert deleted and not build.exists()
assert output.getvalue().count('PASS removed clone build folder') == 1
# An interrupted acquisition never claims successful removal.
@contextlib.contextmanager
def no_lease(**kwargs):
    yield
output = io.StringIO()
with patch.object(prep, 'leases', no_lease), contextlib.redirect_stdout(output):
    with r.clone_build():
        pass
assert build.exists()
assert 'PASS removed clone build folder' not in output.getvalue()
# A cleanup error releases the leases, propagates, and never prints PASS.
output = io.StringIO()
with patch.object(prep.shutil, 'rmtree', side_effect=OSError('cleanup denied')), contextlib.redirect_stdout(output):
    try:
        with r.clone_build():
            (build/'nested').mkdir()
    except OSError as error:
        assert str(error) == 'cleanup denied'
    else:
        raise AssertionError('cleanup error suppressed')
assert not (build/'build.lock').exists()
assert not (r.JOB.parent/'build.lock').exists()
assert 'PASS removed clone build folder' not in output.getvalue()
# A fresh acquisition removes the retained partial build after the error.
with r.clone_build():
    assert build.is_dir()
assert not build.exists()
# Run the default/self-checkout branch in the disposable checkout too.
r.__file__ = str(r.REPO/'tools/rebind_soak_routes.py')
r.REPO = Path(r.__file__).resolve().parents[1]
canonical = r.REPO/'build-verify'
canonical.mkdir()
(canonical/'keep.obj').write_bytes(b'canonical build')
before = canonical.stat().st_mtime_ns
with r.clone_build():
    assert (canonical/'keep.obj').read_bytes() == b'canonical build'
assert canonical.stat().st_mtime_ns == before
assert (canonical/'keep.obj').read_bytes() == b'canonical build'
print('PASS real clone build cleanup: success, failure, fresh clone, main preserved')
'''
        env = dict(os.environ, CAVEWII_SOAK_REPO=str(clone),
                   PYTHONPATH=str(ROOT/'tools'))
        result = subprocess.run([sys.executable, '-c', code], cwd=ROOT,
                                env=env, text=True, capture_output=True)
        retain('clone-build-cleanup', result.stdout+result.stderr)
        self.assertEqual(result.returncode, 0, result.stdout+result.stderr)

    def test_rebind_fresh_checkout_prepares_real_lease_parent(self):
        clone, helpers = self.out/'clone', self.out/'helpers'
        (clone/'tools').mkdir(parents=True)
        (helpers/'alternate25-prep').mkdir(parents=True)
        for path in (ROOT/'tools').glob('*.py'):
            shutil.copy2(path, clone/'tools'/path.name)
        for relative in ('r5_s1_prepare.py', 'alternate25-prep/build_parser25.py'):
            shutil.copy2(rebind.JOB/relative, helpers/relative)
        # Execute from the fresh checkout itself: this was clone_build's early
        # return, unlike --repo pointing to a different checkout.
        code = f'''
from pathlib import Path
import sys
import rebind_soak_routes as r
r.JOB = Path({str(helpers)!r})
sys.path.insert(0, str(r.JOB))
from r5_s1_prepare import leases
build = r.REPO/'build-verify'
assert r.REPO == Path(r.__file__).resolve().parents[1]
assert not build.exists()
with r.clone_build():
    with leases():
        assert (build/'build.lock/walkerfix-r5-s1-owner.txt').is_file()
        assert (r.JOB.parent/'build.lock/walkerfix-r5-s1-owner.txt').is_file()
assert build.is_dir()
assert not (build/'build.lock').exists()
assert not (r.JOB.parent/'build.lock').exists()
# A retained build is reused, not cleared by startup preparation.
(build/'keep.obj').write_bytes(b'retained')
with r.clone_build():
    with leases():
        assert (build/'keep.obj').read_bytes() == b'retained'
assert (build/'keep.obj').read_bytes() == b'retained'
print('PASS fresh self-checkout: real leases acquired/released; existing build retained')
'''
        env = dict(os.environ, CAVEWII_SOAK_REPO=str(clone),
                   PYTHONPATH=str(clone/'tools'))
        result = subprocess.run([sys.executable, '-c', code], cwd=clone,
                                env=env, text=True, capture_output=True, timeout=30)
        retain('fresh-checkout-lease', result.stdout+result.stderr)
        self.assertEqual(result.returncode, 0, result.stdout+result.stderr)

    def test_rebind_lease_parent_file_refused(self):
        build = self.out/'build-verify'
        build.write_bytes(b'foreign file')
        with mock.patch.object(rebind, 'REPO', self.out), \
                mock.patch.object(rebind, '__file__', str(self.out/'tools/rebind_soak_routes.py')):
            with self.assertRaises(FileExistsError) as caught:
                with rebind.clone_build():
                    self.fail('file admitted as lease parent')
        self.assertIn('build-verify', str(caught.exception))
        self.assertEqual(build.read_bytes(), b'foreign file')
        self.assertEqual(sorted(p.name for p in self.out.iterdir()), ['build-verify'])

    def test_rebind_clone_build_refuses_link(self):
        clone, target = self.out/'clone', self.out/'target'
        clone.mkdir()
        target.mkdir()
        sentinel = target/'keep.obj'
        sentinel.write_bytes(b'foreign build must survive')
        build = clone/'build-verify'
        if os.name == 'nt':
            subprocess.run([PS, '-NoProfile', '-NonInteractive', '-Command',
                            f"New-Item -ItemType Junction -Path {quote(build)} -Target {quote(target)} | Out-Null"],
                           check=True, capture_output=True)
            self.assertTrue(build.is_junction())
        else:
            build.symlink_to(target, target_is_directory=True)
            self.assertTrue(build.is_symlink())
        code = f'''
from pathlib import Path
import sys
import rebind_soak_routes as r
r.REPO = Path({str(clone)!r})
sys.path.insert(0, str(r.JOB))
from r5_s1_prepare import leases
for self_checkout in (False, True):
    if self_checkout:
        r.__file__ = str(r.REPO/'tools/rebind_soak_routes.py')
    for manager in (r.clone_build(), leases(remove_build=True)):
        try:
            with manager:
                raise AssertionError('linked build admitted')
        except ValueError:
            pass
target = Path({str(target)!r})
assert (target/'keep.obj').read_bytes() == b'foreign build must survive'
assert sorted(p.name for p in target.iterdir()) == ['keep.obj']
assert (r.REPO/'build-verify').resolve() == target.resolve()
print('PASS linked clone build refused by both guards; target intact')
'''
        env = dict(os.environ, CAVEWII_SOAK_REPO=str(clone),
                   PYTHONPATH=str(ROOT/'tools'))
        result = subprocess.run([sys.executable, '-c', code], cwd=ROOT,
                                env=env, text=True, capture_output=True)
        retain('clone-build-linked', result.stdout+result.stderr)
        self.assertEqual(result.returncode, 0, result.stdout+result.stderr)

    def test_rebind_dirty_main_admission(self):
        checkout = subprocess.run(['git', 'rev-parse', '--show-toplevel'], cwd=ROOT,
                                  text=True, capture_output=True)
        if checkout.returncode or Path(checkout.stdout.strip()).resolve() != ROOT.resolve():
            reason = '77: Git checkout required for the real rebind admission check'
            print('SKIP ' + reason, file=sys.stderr)
            self.skipTest(reason)
        # Execute main's admission statements, stopping before output/replay.
        # No replay or clean-tree check is mocked; the historical B4 HEAD and
        # today's actual dirty main checkout are the supplied inputs.
        tree = ast.parse((ROOT/'tools/rebind_soak_routes.py').read_text())
        main = next(n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == 'main')
        statements = []
        for n in main.body:
            if isinstance(n, ast.Assign) and any(isinstance(t, ast.Subscript) for t in n.targets):
                break  # PATH assignment precedes output/replay in both versions.
            statements.append(n)
        scope = dict(vars(rebind))
        argv = sys.argv
        sys.argv = ['rebind_soak_routes.py', '--build-id', 'f175a89_11.07']
        try:
            # A clean CI checkout of a later commit must also refuse B4's
            # stamp. The evidence run here is against the real dirty main.
            dirty = subprocess.check_output(['git', 'status', '--porcelain', '--untracked-files=all'], cwd=ROOT)
            expected = 'dirty_tree' if dirty.strip() else 'commit_stamp_mismatch'
            with self.assertRaisesRegex(ValueError, expected) as e:
                exec(compile(ast.Module(body=statements, type_ignores=[]), '<real-main-admission>', 'exec'), scope)
            retain('dirty-main', str(e.exception))
        finally:
            sys.argv = argv

    @unittest.skipUnless(os.name == 'nt' and sys.version_info >= (3, 13),
                         'B4 Windows/Python3.13+ private-directory DACL regression')
    def test_rebind_pointer_acl(self):
        # A restricted token supplies an Everyone-only restricted access check,
        # reproducing the second operator's lack of OWNER RIGHTS grants. All
        # objects and DACL changes are restricted to this test's temp directory.
        # JOB grants operators Modify, not FILE_DELETE_CHILD (FullControl
        # would incorrectly let this test delete even a protected pointer).
        subprocess.run(['icacls', str(self.out), '/grant', '*S-1-1-0:(OI)(CI)M'],
                       check=True, capture_output=True)
        tree = ast.parse((ROOT/'tools/rebind_soak_routes.py').read_text())
        main = next(n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == 'main')
        assignment = next(n for n in main.body if isinstance(n, ast.Assign)
                          and any(isinstance(t, ast.Name) and t.id == 'out' for t in n.targets))
        scope = dict(vars(rebind), JOB=self.out)
        # shared_output uses its defining module's JOB, not the exec globals.
        previous_job = rebind.JOB
        rebind.JOB = self.out
        try:
            exec(compile(ast.Module(body=[assignment], type_ignores=[]), '<real-output-creation>', 'exec'), scope)
        finally:
            rebind.JOB = previous_job
        package = scope['out']
        result = json.loads((FIX/'rebind-current.json').read_text())
        rebind.write(package/'current.json', result)
        target = self.out/'rebind-current.json'
        os.replace(package/'current.json', target)
        source = self.out/'next.json'
        rebind.write(source, result)
        adv = ctypes.WinDLL('advapi32', use_last_error=True)
        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        from ctypes import wintypes as wt
        class SID_ATTR(ctypes.Structure):
            _fields_ = [('Sid', wt.LPVOID), ('Attributes', wt.DWORD)]
        adv.OpenProcessToken.argtypes = [wt.HANDLE, wt.DWORD, ctypes.POINTER(wt.HANDLE)]
        adv.ConvertStringSidToSidW.argtypes = [wt.LPCWSTR, ctypes.POINTER(wt.LPVOID)]
        adv.CreateRestrictedToken.argtypes = [wt.HANDLE, wt.DWORD, wt.DWORD, wt.LPVOID,
            wt.DWORD, wt.LPVOID, wt.DWORD, ctypes.POINTER(SID_ATTR), ctypes.POINTER(wt.HANDLE)]
        adv.ImpersonateLoggedOnUser.argtypes = [wt.HANDLE]
        kernel.GetCurrentProcess.restype = wt.HANDLE
        kernel.CloseHandle.argtypes = [wt.HANDLE]
        kernel.LocalFree.argtypes = [wt.LPVOID]
        token, restricted, sid = wt.HANDLE(), wt.HANDLE(), wt.LPVOID()
        def checked(ok):
            if not ok:
                raise ctypes.WinError(ctypes.get_last_error())
        checked(adv.OpenProcessToken(kernel.GetCurrentProcess(), 0xF01FF, ctypes.byref(token)))
        try:
            checked(adv.ConvertStringSidToSidW('S-1-1-0', ctypes.byref(sid)))
            checked(adv.CreateRestrictedToken(token, 0, 0, None, 0, None, 1,
                                             ctypes.byref(SID_ATTR(sid, 0)), ctypes.byref(restricted)))
            checked(adv.ImpersonateLoggedOnUser(restricted))
            failure = None
            try:
                os.replace(source, target)  # actual failing operation, no mock
            except OSError as error:
                failure = error
            finally:
                checked(adv.RevertToSelf())
            if failure:
                retain('pointer-acl', repr(failure)+' winerror='+str(failure.winerror))
                raise failure
        finally:
            if restricted: kernel.CloseHandle(restricted)
            if sid: kernel.LocalFree(sid)
            kernel.CloseHandle(token)
        self.assertEqual(json.loads(target.read_text()), result)
        retain('pointer-acl', 'PASS real os.replace: pointer retains shared parent ACL across operators')

    def test_fixture_digests(self):
        for relative, entry in json.loads((FIX/'PROVENANCE.json').read_text()).items():
            raw = (FIX/relative).read_bytes()
            if relative.endswith('.gz'):
                raw = gzip.decompress(raw)
            self.assertEqual(hashlib.sha256(raw).hexdigest(), entry['sha256'], relative)
            self.assertEqual(len(raw), entry['bytes'], relative)

    def test_fixture_privacy(self):
        private = [ipaddress.ip_network(cidr) for cidr in
                   ('10.0.0.0/8', '172.16.0.0/12', '192.168.0.0/16', '100.64.0.0/10')]
        for path in FIX.rglob('*'):
            if not path.is_file():
                continue
            raw = path.read_bytes()
            payloads = [raw, gzip.decompress(raw)] if path.suffix == '.gz' else [raw]
            for payload in payloads:
                for match in re.finditer(rb'(?<![\d.])(?:\d{1,3}\.){3}\d{1,3}(?![\d.])', payload):
                    try:
                        address = ipaddress.ip_address(match[0].decode())
                    except ValueError:
                        continue
                    self.assertFalse(any(address in subnet for subnet in private), path)
                self.assertIsNone(re.search(rb'(?i)[a-z]:[\\/]+Users[\\/]+|/(?:home|Users)/', payload), path)
                self.assertIsNone(re.search(rb'(?i)(?:AUTH\s+|CW_STAGE_TOKEN\s*[=:]\s*[\x22\x27]?)[a-z0-9_-]{16,}', payload), path)

    def test_row7_real_fixture_upload(self):
        snapshot = json.loads((FIX/'r7/saves-manifest.json').read_text())
        original = json.loads((FIX/'r7/fixture.json').read_text())
        with StagePeer(snapshot) as peer:
            result = fixtures.remote_corrupt_world('127.0.0.1', self.out/'backup',
                original['run_id'], FIX/'r7/source', slot=original['slot'], port=peer.port)
            self.assertEqual(result['status'], 'PASS')
            self.assertEqual({k: result[k] for k in original['witness']}, original['witness'])
            record = json.loads((self.out/'backup/fixture.json').read_text())
            self.assertTrue(record['complete'])
            self.assertEqual(set(peer.files), set(record['created_files']))
            self.assertEqual(peer.baseline, {n: dict(sha256=d, bytes=snapshot['sizes'].get(n, 0))
                                           for n, d in snapshot['before'].items()})
            retain('row7-protocol-control', 'PASS HEAD-capable control: real B4 fixture staged/read back over CWSTAGE4\n'
                   + '\n'.join(peer.commands))

    def test_row7_reset_diagnostic(self):
        snapshot = json.loads((FIX/'r7/saves-manifest.json').read_text())
        data = (FIX/'r7/source/level.dat').read_bytes()
        path = fixtures.REMOTE_SAVES+'/NPJ_R7_remote_1107/level.dat'
        self.assertEqual(len(data), 347)
        errors = io.StringIO()
        with StagePeer(snapshot, reset_put=True) as peer, contextlib.redirect_stderr(errors):
            stage = fixtures.StageTransport('127.0.0.1', port=peer.port)
            with self.assertRaises(ConnectionResetError) as reset:
                stage.put(path, data)
            # Existing idempotent-write recovery is exercised with the SAME
            # transport and real bytes. It already worked before ROBOTFIX.
            fixtures.remote_put_verified(stage, path, data)
            self.assertEqual(peer.files[path], data)
            self.assertEqual(peer.resets, 1)
        tail = '\n'.join(''.join(traceback.format_exception(reset.exception)).splitlines()[-4:])
        retain('row7-reset-diagnostic', repr(reset.exception)+'\n'+errors.getvalue()+'\nB4 tail -4:\n'+tail)
        if hasattr(reset.exception, 'add_note'):
            self.assertIn('Stage command=CWSTAGE4 347 ', tail)
            self.assertIn(path, tail)
        self.assertIn('[stage-transport] command=CWSTAGE4 347 ', errors.getvalue())
        self.assertIn(path, errors.getvalue())
        self.assertNotIn(os.environ.get('CW_STAGE_TOKEN') or 'not-a-token', errors.getvalue())

    def test_tcp_wire_retention(self):
        raw = gzip.decompress((FIX/'b4_s4_actions2/telemetry.ndjson.gz').read_bytes())
        listener = socket.socket()
        listener.bind(('127.0.0.1', 0))
        listener.listen()
        errors = []
        def serve():
            try:
                listener.settimeout(5)
                conn, _ = listener.accept()
                with conn:
                    conn.sendall(raw)
            except Exception as e:
                errors.append(repr(e))
        thread = threading.Thread(target=serve, daemon=True)
        thread.start()
        log = io.StringIO()
        try:
            with contextlib.redirect_stdout(log):
                result = tel.run_tcp_pull(tel._selftest_args(self.out,
                    'b4_s4_actions2_s12345', 'split_actions_6m', expected_build='f175a89_11.07',
                    require_residency=True, residency_require_moving='host,guest',
                    tcp_connect_host='127.0.0.1', tcp_connect_port=listener.getsockname()[1],
                    duration=0, connect_timeout=1))
            thread.join(5)
            self.assertFalse(thread.is_alive())
            self.assertFalse(errors)
            self.assertEqual(result, 0, log.getvalue())
            self.assertEqual((self.out/'telemetry-wire.bin').read_bytes(), raw)
        finally:
            listener.close()
        retain('wire-retention', 'PASS byte-exact real TCP replay of B4 normalized tape; missing malformed wire NOT reconstructed\n'
               + hashlib.sha256(raw).hexdigest())

    def test_portal_failures_remain_failures(self):
        # N1/N2/N5 are explicit device failures, not a host judge invention.
        # N0/N3 lack completion rows; do not synthesize one from a boot trace.
        for leg, expected in [(0, None), (1, 'race_not_reached'), (2, 'race_not_reached'),
                              (3, None), (5, 'marker_emit_blocked')]:
            rows = [json.loads(l) for l in gzip.decompress(
                (FIX/f'b4_s4_n{leg}/telemetry.ndjson.gz').read_bytes()).splitlines()]
            c = tel.Collector(tel._selftest_args(self.out/f'n{leg}', rows[0]['run_id'],
                                               'split_portal_quit_4m', expected_build='f175a89_11.07'))
            with contextlib.redirect_stdout(io.StringIO()):
                for row in rows:
                    c.process(row)
            if expected:
                self.assertIn(expected, c.fail_reason)
            else:
                self.assertFalse(c.done)
                self.assertFalse(any(r.get('event') == 'profile_done' for r in rows))
            self.assertFalse(c.pass_reason)
        retain('portal-controls', 'PASS negative controls: N1/N2 race_not_reached; N5 marker_emit_blocked; N0/N3 no completion, no invented PASS')

    def test_raw_replay_does_not_hide_a_damaged_record(self):
        raw = gzip.decompress((FIX/'b4_s4_actions2/telemetry.ndjson.gz').read_bytes())
        source = self.out/'replay'
        source.mkdir()
        (source/'telemetry.ndjson').write_bytes(raw)
        lines = raw.splitlines(keepends=True)
        at = next(i for i, line in enumerate(lines) if json.loads(line).get('event') == 'heartbeat'
                  and json.loads(line).get('tick') == 230)
        # Explicit fault injection, NOT the missing B4 wire row: truncate a
        # real B4 heartbeat. It must not disappear behind the valid normalized
        # journal. No generated telemetry fields or invented PASS fixture.
        damaged = b''.join(lines[:at]+[lines[at][:1023]+b'\n']+lines[at+1:])
        (source/'telemetry-wire.bin').write_bytes(damaged)
        command = [sys.executable, str(ROOT/'tools/wii_telemetry_server.py'), '--replay', str(source),
                   '--profile', 'split_actions_6m', '--require-residency',
                   '--residency-require-moving', 'host,guest']
        result = subprocess.run(command, cwd=ROOT, text=True, capture_output=True, timeout=30)
        retain('wire-replay-negative', result.stdout+result.stderr)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('undecodable telemetry line after rza began', result.stdout)
        self.assertEqual((source/'telemetry.ndjson').read_bytes(), raw)


if __name__ == '__main__':
    result = unittest.main(exit=False).result
    if not result.wasSuccessful():
        sys.exit(1)
    if result.testsRun == len(result.skipped) and result.skipped and all(
            reason.startswith('77:') for _, reason in result.skipped):
        sys.exit(77)
