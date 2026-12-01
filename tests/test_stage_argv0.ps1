$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$allowed = @(
    'boot.dol', 'sd:/apps/cavex-recrafted/boot.dol', 'usb:/apps/cavex-recrafted/boot.dol',
    'sd:/apps/CavEX/boot.dol', 'usb:/apps/CavEX/boot.dol'
)
$rejected = @(
    'sd:/apps/cavex/boot.dol', 'usb:/apps/cavex/boot.dol',
    'SD:/apps/CavEX/boot.dol', 'USB:/apps/CavEX/boot.dol',
    'sd:/apps/CAVEX/boot.dol', 'usb:/apps/Cavex/boot.dol',
    'sd:/Apps/CavEX/boot.dol', 'usb:/apps/CavEX/BOOT.DOL',
    'sd:/apps/CavEX/boot.dol/', 'usb:/apps/CavEX/boot.dol ',
    'sd:/apps/CavEX/boot.dol.bak', 'usb:/apps/CavEX/../boot.dol',
    "sd:/apps/CavEX/boot.dol`n", 'junk', 'boot.dol extra'
)
$failures = 0
foreach($file in @('run_staged_wii_hardware.ps1', 'stage_wii_dol.ps1')) {
    $tokens = $null
    $parseErrors = $null
    $ast = [System.Management.Automation.Language.Parser]::ParseFile(
        (Join-Path $repo "tools/$file"), [ref]$tokens, [ref]$parseErrors)
    if($parseErrors.Count) { throw "Parse error in ${file}: $parseErrors" }
    $parameter = @($ast.ParamBlock.Parameters | Where-Object {
        $_.Name.VariablePath.UserPath -eq 'Argv0'
    })
    if($parameter.Count -ne 1) { throw "Expected one Argv0 parameter in $file" }
    # Bind the real production parameter, including its attributes, without
    # executing a script body that could contact the rig or modify its card.
    $probe = [scriptblock]::Create("param($($parameter[0].Extent.Text))`n'accepted'")
    foreach($value in $allowed + $rejected) {
        $accepted = $true
        try { & $probe -Argv0 $value | Out-Null }
        catch [System.Management.Automation.ParameterBindingException] {
            $accepted = $false
        }
        $expected = $allowed -ccontains $value
        if($accepted -ne $expected) {
            Write-Output "FAIL $file argv0=<$value> accepted=$accepted expected=$expected"
            ++$failures
        }
    }
}
if($failures) { throw "$failures argv0 parameter checks failed" }
Write-Output "PASS test_stage_argv0: $((($allowed.Count + $rejected.Count) * 2)) parameter checks"
