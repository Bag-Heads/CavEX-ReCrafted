param(
    [Parameter(Mandatory=$true)]
    [string]$WiiHost,
    [Parameter(Mandatory=$true)]
    [string]$RunId,
    [ValidateSet("heartbeat_selftest","far_idle_2m","far_walk_6m","perf_stress_5m","watchdog_inject","redstone_clock_2m","menus_dwell","menus_dwell_creative","save_migrate","mp_connect_smoke","mp_lan_walk_10m","mp_reconnect_soak","keepup_walk_6m","split_anchor_6m","split_play_2m","split_play_8m","split_actions_6m","split_recovery_6m","mp_chat_login_3m","mp_chat_chord_1m","mp_play_10m","mp_pause_menu_3m","split_portal_quit_4m","split_dims_6m","mob_motion_2m","host_vehicle_smoke_8m","pool_selftest_3m","split_regrow_8m","split_offer_piston_2m","world_copy_convert","save_reload_3m","new_player_journey","split_nether_death_3m","split_guest_respawn_3m","pickup_reload_3m","split_menus_perf_5m","split_sep_ow_6m","split_sep_nether_6m","split_sep_dual_6m")]
    [string]$Profile = "heartbeat_selftest",
    [switch]$ServiceDiagnostic,
    [ValidateRange(0,180)]
    [int]$SoakMinutes = 0,
    [Alias("cw-vehicle-kind")]
    [ValidateSet("", "boat", "pig", "cart")]
    [string]$VehicleKind = "",
    [string]$VehicleManifest = "",
    [int]$TelemetryPort = 39017,
    [int]$ConnectTimeout = 240,
    [int]$FirstHeartbeatTimeoutSeconds = 45,
    [int]$StaleTimeoutSeconds = 5,
    [string]$OutRoot = "",
    [string]$Python = "",
    [switch]$ReleaseGate,
    [switch]$RequireTntEvidence,
    # pickup_reload_3m (PICKUP-WII-ROW): exactly one of the two legs.
    # -PickupCut: the cut leg; the collector runs this tree's fixed
    # tools/wii_power_ble.py hard_cycle (no caller-supplied command) once the
    # pickup chunk was durably written after the pickup, and certifies the cut
    # by the console going silent.
    # -PickupCutResult: the reload leg; the cut leg's PASS.json.
    [switch]$PickupCut,
    [string]$PickupCutResult = "",
    [switch]$RequireResidency,
    [string[]]$ResidencyRequireMoving = @(),
    [switch]$ResidencyAllowInduced,
    [string]$ResidencyFault = "",
    [string]$ExpectedBuild = "",
    [string[]]$Journey = @(),
    [string]$Argv0 = "",
    [ValidateSet("sd", "usb")]
    [string]$Device = "sd",
    [int]$StagePort = 39019,
    [string]$StageToken = "",
    [int]$StageReportConnectTimeoutSeconds = 60,
    [int]$FailFastEngageSeconds = 0,
    [int]$MinMem1FreeKb = 0,
    [int]$MinMem2LargestKb = 0,
    [int]$MaxFreezeMs = 0,
    [int]$MaxSaveFails = -1,
    [double]$MinConnectedRatio = 0.0
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot 'soak_options.ps1')
Assert-SoakOptions -Profile $Profile -Minutes $SoakMinutes -ServiceDiagnostic:$ServiceDiagnostic
$Device = $Device.ToLowerInvariant()
if($Argv0 -and $Argv0 -cnotmatch '\A(boot\.dol|(sd|usb):/apps/(cavex-recrafted|CavEX)/boot\.dol)\z') { throw 'Invalid Argv0' }
if($Argv0 -cmatch '^(sd|usb):/') {
    $argvDevice = $Matches[1]
    if($PSBoundParameters.ContainsKey('Device') -and $Device -ne $argvDevice) { throw 'Conflicting Device and Argv0 devices' }
    $Device = $argvDevice
}

if([string]::IsNullOrWhiteSpace($ExpectedBuild)) {
    throw "-ExpectedBuild is required: supply the embedded build ID of the staged .dol."
}
if($Journey.Count -gt 0) {
    . (Join-Path $PSScriptRoot 'new_player_card_step.ps1')
    Assert-NpjJourneyOptions -Profile $Profile -Journey $Journey
}
if($ServiceDiagnostic -and $Profile -ne "perf_stress_5m") {
    throw "-ServiceDiagnostic requires perf_stress_5m."
}
if($ResidencyRequireMoving.Count -gt 0) {
    $legs = ($ResidencyRequireMoving -join ",").Trim()
    if($legs -cnotmatch '^(none|(host|guest)(:[0-3])?(,(host|guest)(:[0-3])?)*)$') {
        throw "-ResidencyRequireMoving must be host|guest[:0-3] comma separated, or none."
    }
}
if($ResidencyFault) {
    if($ResidencyFault -cnotmatch '^(host|guest)@([1-9][0-9]*)$' -or
       [long]$Matches[2] -gt 3600) {
        throw "-ResidencyFault must be host@seconds or guest@seconds (1..3600)."
    }
    $RequireResidency = $true
    $ResidencyAllowInduced = $true
}
if(($Profile -eq "host_vehicle_smoke_8m") -ne (-not [string]::IsNullOrWhiteSpace($VehicleKind))) {
    throw "-VehicleKind boat|pig|cart is required only for host_vehicle_smoke_8m."
}
if($Profile -eq "host_vehicle_smoke_8m" -and [string]::IsNullOrWhiteSpace($VehicleManifest)) {
    throw "host_vehicle_smoke_8m requires -VehicleManifest (frozen release/config/mode provenance)."
}

if($ReleaseGate -and $Profile -notin @("keepup_walk_6m", "far_walk_6m")) {
    throw "-ReleaseGate requires keepup_walk_6m or far_walk_6m; other profiles collect stability evidence without this switch."
}
$RepoRoot = Split-Path -Parent $PSScriptRoot

function Resolve-Python {
    if(-not [string]::IsNullOrWhiteSpace($Python)) { return $Python }
    $cmd = Get-Command python -ErrorAction SilentlyContinue
    if($cmd) { return $cmd.Source }
    $cmd = Get-Command python3 -ErrorAction SilentlyContinue
    if($cmd) { return $cmd.Source }
    $cmd = Get-Command py -ErrorAction SilentlyContinue
    if($cmd) { return $cmd.Source }
    throw "python not found on PATH"
}

if([string]::IsNullOrWhiteSpace($OutRoot)) {
    $OutRoot = Join-Path $RepoRoot "tmp\wii_runs\$RunId"
}
New-Item -ItemType Directory -Force -Path $OutRoot | Out-Null

# A verdict file left by a previous attempt against the same run id would be
# reported as THIS run's verdict below if the collector dies verdict-less --
# and a stale PASS.json would even validate (same run id/profile/build), a
# false-PASS hole (observed with a stale FAIL 2026-08-08). Quarantine any
# pre-existing verdicts before the collector starts.
foreach($stale in @("PASS.json", "FAIL.json", "summary.md")) {
    $stalePath = Join-Path $OutRoot $stale
    if(Test-Path $stalePath) {
        $stamp = (Get-Item $stalePath).LastWriteTime.ToString("yyyyMMdd_HHmmss")
        Move-Item -Force $stalePath (Join-Path $OutRoot "$stale.stale-$stamp")
        Write-Host "[collect-staged] quarantined stale $stale (mtime $stamp) from a previous attempt"
    }
}

$pythonExe = Resolve-Python
$expectedBuild = $ExpectedBuild
$collector = Join-Path $RepoRoot "tools\wii_telemetry_server.py"
$args = @(
    $collector,
    "--out", $OutRoot,
    "--run-id", $RunId,
    "--profile", $Profile,
    "--expected-build", $expectedBuild,
    "--tcp-connect-host", $WiiHost,
    "--tcp-connect-port", "$TelemetryPort",
    "--connect-timeout", "$ConnectTimeout",
    "--first-heartbeat-timeout", "$FirstHeartbeatTimeoutSeconds",
    "--stale-timeout", "$StaleTimeoutSeconds"
)

Write-Host "[collect-staged] run_id=$RunId profile=$Profile expected_build=$expectedBuild"
Write-Host "[collect-staged] waiting for CaveWii telemetry on ${WiiHost}:$TelemetryPort"
if($VehicleKind) { $args += @("--cw-vehicle-kind", $VehicleKind, "--vehicle-manifest", $VehicleManifest) }
if($SoakMinutes) { $args += @("--soak-minutes", "$SoakMinutes", "--duration", "$($SoakMinutes * 60)") }
if($ServiceDiagnostic) { $args += @("--duration", "600", "--require-service-exposure") }
foreach($option in ($Journey -join ',').Split(',')) {
    if($option) { $args += @("--cw-npj", $option) }
}
if($ReleaseGate) { $args += "--release-gate" }
if($RequireTntEvidence) { $args += "--require-tnt-evidence" }
if(($Profile -eq "pickup_reload_3m") -ne [bool]($PickupCut -or $PickupCutResult) -or
   ($PickupCut -and $PickupCutResult)) {
    throw "pickup_reload_3m needs exactly one of -PickupCut (cut leg) or -PickupCutResult (reload leg); no other profile takes them."
}
if($PickupCut) { $args += "--pickup-cut" }
if($PickupCutResult) { $args += @("--pickup-cut-result", (Resolve-Path -LiteralPath $PickupCutResult).Path) }
if($RequireResidency) { $args += "--require-residency" }
if($ResidencyRequireMoving.Count -gt 0) {
    $args += @("--residency-require-moving", ($ResidencyRequireMoving -join ","))
}
if($ResidencyAllowInduced) { $args += "--residency-allow-induced" }
if($ResidencyFault) { $args += @("--residency-expect-fault", $ResidencyFault) }
if($Profile -eq 'split_dims_6m') { $args += '--require-wii-budget' }
if($FailFastEngageSeconds -gt 0) { $args += @("--fail-fast-engage-s", "$FailFastEngageSeconds") }
if($MinMem1FreeKb -gt 0) { $args += @("--min-mem1-free-kb", "$MinMem1FreeKb") }
if($MinMem2LargestKb -gt 0) { $args += @("--min-mem2-largest-kb", "$MinMem2LargestKb") }
if($MaxFreezeMs -gt 0) { $args += @("--max-freeze-ms", "$MaxFreezeMs") }
if($MaxSaveFails -ge 0) { $args += @("--max-save-fails", "$MaxSaveFails") }
if($MinConnectedRatio -gt 0.0) { $args += @("--min-connected-ratio", "$MinConnectedRatio") }
& $pythonExe @args

$reportError = $null
if($Argv0 -or $Device -eq 'usb') {
    # Stage must be listening again after the game stops. Preserve the
    # telemetry verdict if report collection fails, and report that debt.
    $mailbox = Join-Path $OutRoot 'stage_mailbox'
    try {
        & (Join-Path $PSScriptRoot 'get_wii_stage_manifest.ps1') -WiiHost $WiiHost `
            -Device $Device -Argv0 $Argv0 -Port $StagePort -StageToken $StageToken `
            -ConnectTimeoutSeconds $StageReportConnectTimeoutSeconds `
            -OutFile (Join-Path $mailbox 'manifest.json') -ReportsDirectory $mailbox
    } catch {
        $reportError = $_.Exception.Message
        Write-Warning "[collect-staged] report collection pending: $reportError"
    }
}

$pass = Join-Path $OutRoot "PASS.json"
$fail = Join-Path $OutRoot "FAIL.json"
if(Test-Path $pass) {
    & (Join-Path $RepoRoot "tools\validate_wii_pass.ps1") `
        -PassPath $pass `
        -ExpectedRunId $RunId `
        -ExpectedProfile $Profile `
        -ExpectedBuild $expectedBuild `
        -VehicleKind $VehicleKind -VehicleManifest $VehicleManifest -Python $pythonExe
    if($reportError) { throw "Telemetry PASS retained at $pass; report collection pending: $reportError" }
    Write-Host "[PASS] $pass"
    Get-Content (Join-Path $OutRoot "summary.md")
    exit 0
}
if(Test-Path $fail) {
    Write-Host "[FAIL] $fail"
    Get-Content (Join-Path $OutRoot "summary.md")
    exit 1
}
throw "collector exited without PASS.json or FAIL.json; see $OutRoot"
