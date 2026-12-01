"""Offline route preflight and mocked staging; never executes a Wii runner."""
import base64
import hashlib
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
POWERSHELL = shutil.which('pwsh') or shutil.which('powershell')


def quoted(value):
    return "'" + str(value).replace("'", "''") + "'"


@unittest.skipUnless(POWERSHELL, 'PowerShell is required for offline staging preflight')
class SoakRouteOptionsTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='cw-soak-route-')
        self.addCleanup(self.tmp.cleanup)
        self.directory = Path(self.tmp.name)
        self.prefix = self.directory / 'planned route [one]'
        self.dol = self.directory / 'game.dol'
        self.dol.write_bytes(b'binary\0CaveWii (impl. B1.7.3) abcdef0_11.05\0tail')
        self.write_route(0)

    def write_route(self, actor, seed='12345', dim=None, seconds=660, build='abcdef0_11.05',
                    count=2, body='0 64 0\r\n1 64 0\r\n'):
        if dim is None:
            dim = -1 if actor else 0
        raw = (f'CWSOAK_ROUTE 1 {build} {seed} {actor} {dim} {seconds} {count}\r\n'
               + body).encode('ascii')
        Path(f'{self.prefix}.p{actor}.route').write_bytes(raw)
        self.write_world()
        return raw

    def write_world(self, leaf='PlannedWorld', records=None):
        route0 = Path(f'{self.prefix}.p0.route').read_bytes().splitlines()[0].decode().split()
        routes = [Path(f'{self.prefix}.p{actor}.route') for actor in (0, 1)
                  if Path(f'{self.prefix}.p{actor}.route').exists()]
        records = records or [('level.dat', 1, '0'*64)]
        text = f'CWSOAK_WORLD 1 {route0[2]} {route0[3]} {leaf.encode().hex()} {len(routes)} {len(records)}\n'
        text += ''.join(f'{actor} {hashlib.sha256(path.read_bytes()).hexdigest()}\n'
                        for actor, path in enumerate(routes))
        text += ''.join(f'{name.encode().hex()} {size} {digest}\n' for name, size, digest in records)
        Path(f'{self.prefix}.world').write_bytes(text.encode())
        return text

    def run_ps(self, code):
        script = self.directory / 'case.ps1'
        script.write_text("$ErrorActionPreference = 'Stop'\n"
                          f". {quoted(ROOT / 'tools/soak_options.ps1')}\n"
                          f"$prefix = {quoted(self.prefix)}\n$dol = {quoted(self.dol)}\n"
                          "function Assert($ok, $message) { if(-not $ok) { throw $message } }\n"
                          "function Refuses([scriptblock]$body) {\n"
                          " $refused = $false; try { & $body | Out-Null } catch { $refused = $true }\n"
                          " Assert $refused 'invalid options were accepted'\n}\n" + code,
                          encoding='utf-8-sig')
        result = subprocess.run([POWERSHELL, '-NoProfile', '-NonInteractive',
                                 '-ExecutionPolicy', 'Bypass', '-File', str(script)],
                                cwd=ROOT, text=True, capture_output=True, timeout=40)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout

    def plan(self, extra=''):
        return ("Get-SoakRoutePlan -Profile far_walk_6m -Minutes 11 -Prefix $prefix "
                "-DolPath $dol -RemotePrefix 'sd:/apps/cavex-recrafted/cw_soak_route' "
                "-AutoloadName PlannedWorld " + extra)

    def test_default_and_stationary_options_unchanged(self):
        self.run_ps("""
foreach($profile in @('far_walk_6m','split_anchor_6m','split_dims_6m','mp_lan_walk_10m')) {
 Assert (-not (Get-SoakRouteOptions -Profile $profile -Minutes 0).Enabled) 'short profile armed route'
 Refuses { Get-SoakRouteOptions -Profile $profile -Minutes 11 }
}
foreach($profile in @('perf_stress_5m','save_reload_3m')) {
 Assert (-not (Get-SoakRouteOptions -Profile $profile -Minutes 60).Enabled) 'stationary route armed'
 Refuses { Get-SoakRouteOptions -Profile $profile -Minutes 60 -Prefix $prefix }
}
Refuses { Get-SoakRouteOptions -Profile far_walk_6m -Minutes 0 -Prefix $prefix }
Assert ((Get-SoakDuration -Minutes 0 -DefaultSeconds 360) -eq 360) 'default duration changed'
""")

    def test_local_spaces_literal_bytes_and_default_seed(self):
        raw = Path(f'{self.prefix}.p0.route').read_bytes()
        expected = base64.b64encode(raw).decode()
        self.run_ps(f"$p = {self.plan()}\n"
                    "Assert ($p.Seed -ceq '12345') 'default seed was not pinned'\n"
                    "Assert ($p.Files.Count -eq 2) 'route/world missing'\n"
                    f"Assert ([Convert]::ToBase64String($p.Files[0].Bytes) -ceq '{expected}') 'route bytes changed'\n"
                    "Assert ($p.Files[0].RemotePath -ceq 'sd:/apps/cavex-recrafted/cw_soak_route.p0.route') 'remote path'\n")

    def test_seed_duration_and_build_mismatches_refused(self):
        self.run_ps(f"Refuses {{ {self.plan('-Seed 42')} }}\n"
                    f"Refuses {{ {self.plan('-Seed not_a_seed')} }}\n"
                    "Refuses { Get-SoakRoutePlan -Profile far_walk_6m -Minutes 12 -Prefix $prefix -DolPath $dol }\n")
        self.write_route(0, build='abcdef1_11.05')
        self.run_ps(f"Refuses {{ {self.plan()} }}")
        self.write_route(0, seed='42')
        self.run_ps(f"$p = {self.plan('-Seed 42')}\nAssert ($p.Seed -ceq '42') 'explicit seed lost'")

    def test_ambiguous_build_refused_and_dol_snapshot_retained(self):
        self.dol.write_bytes(self.dol.read_bytes() + b'CaveWii (impl. B1.7.3) abcdef1_11.05\0')
        self.run_ps(f"Refuses {{ {self.plan()} }}")
        self.dol.write_bytes(b'CaveWii (impl. B1.7.3) abcdef0_11.05\0')
        self.run_ps(f"$p = {self.plan()}\n"
                    "$before = [Convert]::ToBase64String($p.DolBytes)\n"
                    "[IO.File]::WriteAllText($dol, 'replaced after preflight')\n"
                    "Assert ([Convert]::ToBase64String($p.DolBytes) -ceq $before) 'DOL snapshot changed'\n")

    def test_full_signed_seed_range_is_exact(self):
        for seed in ('-9223372036854775808', '9223372036854775807'):
            with self.subTest(seed=seed):
                self.write_route(0, seed=seed)
                self.run_ps(f"$p = {self.plan('-Seed ' + seed)}\n"
                            f"Assert ($p.Seed -ceq '{seed}') 'seed precision lost'\n")

    def test_missing_split_actor_and_wrong_dimension_refused(self):
        call = "Get-SoakRoutePlan -Profile split_dims_6m -Minutes 11 -Prefix $prefix -DolPath $dol -AutoloadName PlannedWorld"
        self.run_ps(f"Refuses {{ {call} }}")
        self.write_route(1, dim=0)
        self.run_ps(f"Refuses {{ {call} }}")
        self.write_route(1)
        self.run_ps(f"$p = {call}\nAssert ($p.Files.Count -eq 3) 'split/world files missing'")
        self.write_route(0, dim=-1)
        self.run_ps(f"Refuses {{ {call} }}")

    def test_anchor_requires_two_overworld_actors(self):
        call = "Get-SoakRoutePlan -Profile split_anchor_6m -Minutes 11 -Prefix $prefix -DolPath $dol -AutoloadName PlannedWorld"
        self.run_ps(f"Refuses {{ {call} }}")
        self.write_route(1, dim=-1)
        self.run_ps(f"Refuses {{ {call} }}")
        self.write_route(1, dim=0)
        self.run_ps(f"$p = {call}\nAssert ($p.Files.Count -eq 3) 'both real anchor actors/world required'")

    def test_complete_body_required_before_admission(self):
        bad = [
            (2, ''),
            (2, '0 64 0\n'),
            (3, '0 64 0\n1 64 0\n'),
            (2, '0 64 0\n1 64\n'),
            (2, '0 64 0\n2147483648 64 0\n'),
            (2, '0 64 0\n-2147483649 64 0\n'),
            (2, '0 64 0\n' + '9'*150 + ' 64 0\n'),
            (2, '0 64 0\n' + '0'*31 + '1 64 0\n'),
            (2, '0 64 0\n1.0 64 0\n'),
            (2, '0 64 0\n1 nope 0\n'),
            (2, '0 64 0\n1 64 1\n'),
            (2, '0 64 0\n2 64 0\n'),
            (2, '0 64 0\n0 64 0\n'),
            (2, '0 64 0\n1 66 0\n'),
            (2, '0 64 0\n1 60 0\n'),
            (2, '30000001 64 0\n30000000 64 0\n'),
            (2, '0 0 0\n1 1 0\n'),
            (2, '0 125 0\n1 124 0\n'),
            (2, '0 64 0\n1 64 0\n2 64 0\n'),
            (2, '0 64 0\n1 64 0\n# trailing data\n'),
        ]
        # One PowerShell invocation checks every retained malformed body.
        cases = []
        for count, body in bad:
            content = (f'CWSOAK_ROUTE 1 abcdef0_11.05 12345 0 0 660 {count}\n' + body).encode()
            encoded = base64.b64encode(content).decode()
            cases.append(f"[IO.File]::WriteAllBytes(\"$prefix.p0.route\", [Convert]::FromBase64String('{encoded}'))\n"
                         f"Refuses {{ {self.plan()} }}\n")
        self.run_ps(''.join(cases))
        self.write_route(0, count=3, body='0 64 0\n1 65 0\n1 62 1\n')
        self.run_ps(f"$p = {self.plan()}\nAssert ($p.Files.Count -eq 2) 'legal jump/drop refused'")

    def test_header_integer_and_size_bounds(self):
        cases = []
        for count in ('-2', '1', '100001', '4294967298', '99999999999999999999'):
            encoded = base64.b64encode(
                f'CWSOAK_ROUTE 1 abcdef0_11.05 12345 0 0 660 {count}\n0 64 0\n1 64 0\n'.encode()).decode()
            cases.append(f"[IO.File]::WriteAllBytes(\"$prefix.p0.route\", [Convert]::FromBase64String('{encoded}'))\n"
                         f"Refuses {{ {self.plan()} }}\n")
        cases.append("[IO.File]::WriteAllText(\"$prefix.p0.route\", 'CWSOAK_ROUTE 1 abcdef0_11.05 12345 0 0 4294967956 2' + [char]10 + '0 64 0 1 64 0')\n"
                     f"Refuses {{ {self.plan()} }}\n")
        cases.append("[IO.File]::WriteAllText(\"$prefix.p0.route\", 'CWSOAK_ROUTE 1 abcdef0_11.05 12345 0 0 660 2' + [char]10 + (' ' * 500) + '0 64 0 1 64 0')\n"
                     f"Refuses {{ {self.plan()} }}\n")
        cases.append("[IO.File]::WriteAllBytes(\"$prefix.p0.route\", [byte[]]::new(6400257))\n"
                     f"Refuses {{ {self.plan()} }}\n")
        cases.append("[IO.File]::WriteAllText(\"$prefix.p0.route\", ('junk ' * 30000))\n"
                     f"Refuses {{ {self.plan()} }}\n")
        self.run_ps(''.join(cases))

    def test_nonflat_and_remote_prestaged_policy(self):
        self.run_ps("""
foreach($override in @('debug.superflat=1','debug.superflat_int=1','debug.superflat=true')) {
 Refuses { Get-SoakRouteOptions -Profile far_walk_6m -Minutes 11 -Prefix $prefix -Overrides $override }
}
Assert ((Get-SoakRouteOptions -Profile far_walk_6m -Minutes 11 -Prefix $prefix -Overrides 'debug.superflat=0').Enabled) 'nonflat rejected'
foreach($bad in @('local route','cw_soak_route','sd:/apps/x/../escape','sd:/apps/x/route --cw-seed 42','sd:/apps//route')) {
 Refuses { Get-SoakRouteOptions -Profile far_walk_6m -Minutes 11 -Prefix $bad -RemoteOnly }
}
$p = Get-SoakRouteOptions -Profile far_walk_6m -Minutes 11 -Prefix 'usb:/apps/CavEX/cw_soak_route' -RemoteOnly
Assert ($p.Enabled -and $p.Seed -ceq '12345') 'remote options failed'
""")

    def test_bad_header_and_nonascii_refused(self):
        for content in (b'CWSOAK_ROUTE 1 short\n',
                        b'CWSOAK_ROUTE 1 abcdef0_11.05 12345 1 0 660 2\n0 64 0\n',
                        b'CWSOAK_ROUTE 1 abcdef0_11.05 12345 0 0 660 100001\n',
                        b'CWSOAK_ROUTE 1 abcdef0_11.05 12345 0 0 660 2\n\xff',
                        b'CWSOAK_ROUTE 1 abcdef0_11.05 12345 0 0 660 2\n\0'):
            with self.subTest(content=content):
                Path(f'{self.prefix}.p0.route').write_bytes(content)
                self.run_ps(f"Refuses {{ {self.plan()} }}")

    def test_world_binding_full_body_and_immutable_snapshot(self):
        valid = Path(f'{self.prefix}.world').read_bytes()
        fields = valid.decode().split()
        cases = []
        for index, value in ((0, 'WRONG'), (1, '2'), (2, 'another_build'), (3, '42'),
                             (4, b'Elsewhere'.hex()), (4, 'c080'), (4, '00'),
                             (5, '0'), (5, '2'), (5, '999999999999999999999'),
                             (6, '0'), (6, '4097'), (6, '4294967297'),
                             (3, '0'*27+'12345'), (5, '0'*31+'1'), (6, '0'*31+'1'),
                             (7, '1'), (8, 'f'*64), (10, '-1'),
                             (10, '0'*24+'1'),
                             (10, '18446744073709551616'), (11, 'G'*64)):
            bad = fields.copy()
            bad[index] = value
            cases.append((' '.join(bad)+'\n').encode())
        cases.extend((valid+b'extra\n', valid[:-10], valid+b'\xff'))
        code = []
        for bad in cases:
            code.append(f"[IO.File]::WriteAllBytes(\"$prefix.world\", [Convert]::FromBase64String('{base64.b64encode(bad).decode()}'))\n"
                        f"Refuses {{ {self.plan()} }}\n")
        encoded = base64.b64encode(valid).decode()
        code.append(f"[IO.File]::WriteAllBytes(\"$prefix.world\", [Convert]::FromBase64String('{encoded}'))\n"
                    f"$p = {self.plan()}\n"
                    "$before = [Convert]::ToBase64String($p.Files[-1].Bytes)\n"
                    "[IO.File]::WriteAllText(\"$prefix.world\", 'changed after preflight')\n"
                    "Assert ([Convert]::ToBase64String($p.Files[-1].Bytes) -ceq $before) 'world snapshot changed'\n"
                    "[IO.File]::WriteAllText(\"$prefix.p0.route\", 'changed route')\n"
                    "Assert ($p.Files[-1].RemotePath.EndsWith('.world')) 'world companion not staged'\n")
        self.run_ps(''.join(code))

    def test_native_numeric_token_capacities_match(self):
        self.write_world(records=[('level.dat','0'*22+'1','0'*64)])
        self.run_ps(f"$p = {self.plan()}\nAssert ($p.Files.Count -eq 2) '23char uint64 refused'")
        for field,value in (('seed','0'*27+'12345'),('seconds','0'*29+'660'),('count','0'*31+'2')):
            self.write_route(0,**{field:value})
            self.run_ps(f"Refuses {{ {self.plan()} }}")
        self.write_route(0,seed='0'*26+'12345',seconds='0'*28+'660',count='0'*30+'2')
        self.run_ps(f"$p = {self.plan()}\nAssert ($p.Files.Count -eq 2) '31char integers refused'")

    def test_world_path_and_size_limits(self):
        bad_names = ('../level.dat','/level.dat','region//a','region/./a','a\\b','a:b',
                     'CON.dat','nul','COM1.foo','LPT9','a.','a ','caf\N{LATIN SMALL LETTER E WITH ACUTE}',
                     'a'*256, 'a'*255+'/'+ 'b'*256, '/'.join(['a']*33+['file']))
        for name in bad_names:
            self.write_world(records=[(name, 1, '0'*64)])
            self.run_ps(f"Refuses {{ {self.plan()} }}")
        for names in (('level.dat','level.dat'),('level.dat','LEVEL.DAT'),('z','a')):
            self.write_world(records=[(name, 1, '0'*64) for name in names])
            self.run_ps(f"Refuses {{ {self.plan()} }}")
        for name in ('a'*255+'/'+ 'b'*255, '/'.join(['a']*32+['file'])):
            self.write_world(records=[(name, 18446744073709551615, '0'*64)])
            self.run_ps(f"$p = {self.plan()}\nAssert ($p.Files.Count -eq 2) 'valid boundary refused'")
        self.write_world(records=[(f'f{i:04d}', 0, '0'*64) for i in range(4096)])
        self.run_ps(f"$p = {self.plan()}\nAssert ($p.Files.Count -eq 2) '4096file boundary refused'\n"
                    "[IO.File]::WriteAllText(\"$prefix.world\", ('a ' * 1000000))\n"
                    f"Refuses {{ {self.plan()} }}\n"
                    "[IO.File]::WriteAllBytes(\"$prefix.world\", [byte[]]::new(8388609))\n"
                    f"Refuses {{ {self.plan()} }}")

    def test_world_leaf_requires_exact_safe_utf8_directory(self):
        self.write_world(leaf='Snow \N{SNOWMAN}')
        self.run_ps(f"$p = {self.plan('-AutoloadName ' + quoted('Snow \N{SNOWMAN}')) .replace('-AutoloadName PlannedWorld ', '')}\n"
                    "Assert ($p.Files.Count -eq 2) 'UTF8 selected leaf refused'")
        for leaf in ('', '.', '..', 'CON.txt','a/b','a\\b','a.','a ', 'a'*64):
            self.write_world(leaf=leaf)
            call = self.plan().replace('-AutoloadName PlannedWorld', '-AutoloadName '+quoted(leaf))
            self.run_ps(f"Refuses {{ {call} }}")

    def test_all_runner_powershell_sources_parse(self):
        self.run_ps("""
foreach($name in @('soak_options.ps1','stage_wii_dol.ps1','run_staged_wii_hardware.ps1','run_wii_hardware.ps1')) {
 $tokens=$null; $errors=$null
 $null = [Management.Automation.Language.Parser]::ParseFile((Join-Path 'tools' $name),[ref]$tokens,[ref]$errors)
 Assert ($errors.Count -eq 0) ('PowerShell AST invalid: '+$name)
}
""")

    def test_child_stage_uses_admitted_snapshot_after_original_mutation(self):
        raw = Path(f'{self.prefix}.world').read_bytes()
        encoded = base64.b64encode(raw).decode()
        self.run_ps(f"$p = {self.plan()}\n"
            "$folder = Join-Path (Split-Path $prefix) 'admitted'\n"
            "$snapshot = Save-SoakRouteSnapshot -Plan $p -Directory $folder\n"
            "[IO.File]::WriteAllText(\"$prefix.world\", 'changed original')\n"
            "[IO.File]::WriteAllText(\"$prefix.p0.route\", 'changed original')\n"
            "[IO.File]::WriteAllText($dol, 'changed original')\n"
            "$prefix = $snapshot.Prefix; $dol = $snapshot.DolPath\n"
            f"$child = {self.plan()}\n"
            f"Assert ([Convert]::ToBase64String($child.Files[-1].Bytes) -ceq '{encoded}') 'child reread changed original'\n"
            "Refuses { Save-SoakRouteSnapshot -Plan $p -Directory $folder }\n")

    def test_stage_route_send_uses_preflight_bytes_and_checks_ack(self):
        source = (ROOT / 'tools/stage_wii_dol.ps1').read_text()
        begin = source.index('        # Publish and verify the exact preflighted route bytes')
        end = source.index('        $argsResult = Send-StageFile', begin)
        block = source[begin:end]
        self.run_ps(f"$soakRoutePlan = {self.plan()}\n" + """
$events = [Collections.Generic.List[string]]::new()
$stream = $null
function Send-StageFile {
 param($Stream,[byte[]]$Bytes,[string]$RemotePath,[switch]$ReplaceBeforeWrite)
 Assert $ReplaceBeforeWrite 'route was not replaced'
 $expectedFile = @($soakRoutePlan.Files | Where-Object { $_.RemotePath -ceq $RemotePath })[0]
 Assert ([Convert]::ToBase64String($Bytes) -ceq [Convert]::ToBase64String($expectedFile.Bytes)) 'not preflight bytes'
 $events.Add('send')
 return [pscustomobject]@{Line='mock pass';RemotePath=$RemotePath;Bytes=$Bytes.Length;Sha256='mock hash'}
}
function Assert-StagePass {
 param($Line,$RemotePath,$ExpectedBytes,$ExpectedSha256)
 Assert ($RemotePath -in @('sd:/apps/cavex-recrafted/cw_soak_route.p0.route','sd:/apps/cavex-recrafted/cw_soak_route.world')) 'wrong acknowledged path'
 Assert ($ExpectedSha256 -ceq 'mock hash' -and $ExpectedBytes -gt 0) 'unchecked ack'
 $events.Add('ack')
}
""" + block + "Assert (($events -join ',') -ceq 'send,ack,send,ack') 'staging order'\n")

    def test_stage_ack_failure_propagates(self):
        source = (ROOT / 'tools/stage_wii_dol.ps1').read_text()
        begin = source.index('        # Publish and verify the exact preflighted route bytes')
        end = source.index('        $argsResult = Send-StageFile', begin)
        block = source[begin:end]
        self.run_ps(f"$soakRoutePlan = {self.plan()}\n" + """
$stream = $null
function Send-StageFile {
 param($Stream,[byte[]]$Bytes,[string]$RemotePath,[switch]$ReplaceBeforeWrite)
 return [pscustomobject]@{Line='mock fail';RemotePath=$RemotePath;Bytes=$Bytes.Length;Sha256='mock hash'}
}
function Assert-StagePass { throw 'route acknowledgement refused' }
Refuses {
""" + block + "}\n")

    def test_runner_wiring_and_preflight_order(self):
        stage = (ROOT / 'tools/stage_wii_dol.ps1').read_text()
        staged = (ROOT / 'tools/run_staged_wii_hardware.ps1').read_text()
        direct = (ROOT / 'tools/run_wii_hardware.ps1').read_text()
        self.assertLess(stage.index('$soakRoutePlan = Get-SoakRoutePlan'), stage.index('$localIp = Get-LocalIpForRemote $WiiHost'))
        self.assertLess(staged.index('$soakRoutePlan = Get-SoakRoutePlan'), staged.index('Invoke-NpjCardStep -Step'))
        self.assertLess(direct.index('$soakRouteOptions = Get-SoakRouteOptions'), direct.index('Invoke-NpjCardStep -Step'))
        self.assertIn('@("-SoakRoutePrefix", $SoakRoutePrefix)', staged)
        self.assertIn('--cw-soak-route $($soakRoutePlan.RemotePrefix)', stage)
        self.assertIn('@("--cw-soak-route", $SoakRoutePrefix)', direct)
        self.assertIn('-Seed $Seed -RemoteOnly', direct)
        self.assertIn('$bytes = $soakRoutePlan.DolBytes', stage)
        self.assertIn('Use run_staged_wii_hardware.ps1', direct)
        self.assertIn('-AutoloadName $AutoloadName', stage)
        self.assertIn('-AutoloadName $AutoloadName', staged)
        self.assertLess(staged.index('$snapshot = Save-SoakRouteSnapshot'),staged.index('Invoke-NpjCardStep -Step'))
        self.assertIn('$SoakRoutePrefix = $snapshot.Prefix',staged)
        self.assertIn('$DolPath = $snapshot.DolPath',staged)
        self.assertLess(stage.index('[soak-route-result]'), stage.index('$runPrepHeader = "CWRUNPREP1'))
        self.assertLess(stage.index('[soak-route-result]'), stage.index('$argsResult = Send-StageFile'))


if __name__ == '__main__':
    unittest.main()
