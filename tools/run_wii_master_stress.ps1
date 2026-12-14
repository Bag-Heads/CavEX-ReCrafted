<#
.SYNOPSIS
    Master 5-suite Wii hardware stress-test runner for CaveWii_v2.

.DESCRIPTION
    Replaces ad-hoc 30-profile test runs with 5 clear, player-focused suites
    that arm the upgraded robot safeguards (fail-fast engagement, MEM1/MEM2
    fragmentation floors, freeze cap, zero save-failure gate, connected-play
    ratio, and split_dims_return_grade.py post-grading) and print a single
    plain-English scorecard table.

    Suites:
      quick_smoke      - heartbeat_selftest, watchdog_inject, redstone_clock_2m
      survival_journey - new_player_journey, save_reload_3m (optional real save)
      split_stress     - split_dims_6m (+ return grader), split_play_8m,
                         split_guest_respawn_3m
      mp_real          - mp_play_10m, mp_pause_menu_3m
      soak_30m         - far_walk_6m (30 min soak), perf_stress_5m (Normal + Peaceful)
      all              - all 5 suites in order

.EXAMPLE
    .\tools\run_wii_master_stress.ps1 -WiiHost 192.168.1.50 -Suite quick_smoke -DryRun
    .\tools\run_wii_master_stress.ps1 -WiiHost 192.168.1.50 -Suite split_stress -DolPath .\CaveWii_v2.dol -LaunchAfterStage
#>
param(
    [string]$WiiHost = "192.168.4.72",

    [ValidateSet("all","quick_smoke","survival_journey","split_stress","mp_real","soak_30m")]
    [string]$Suite = "all",

    [string]$DolPath = "",
    [string]$ExpectedBuild = "",
    [string]$RunIdPrefix = "",
    [string]$OutRoot = "",
    [string]$Seed = "12345",
    [string]$AutoloadName = "",
    [string]$MpEndpoint = "",
    [string]$StageToken = "",
    [string]$LockOwnerPrefix = "",
    [string]$Python = "",
    [int]$StagePort = 39019,
    [int]$TelemetryPort = 39017,
    [ValidateRange(11,180)]
    [int]$SoakMinutes = 30,

    # Stress gate thresholds (passed to wii_telemetry_server.py via run_staged_wii_hardware.ps1)
    [int]$FailFastEngageSeconds = 90,
    [int]$SplitFailFastEngageSeconds = 120,
    [int]$MinMem1FreeKb = 1024,
    [int]$MinMem2LargestKb = 2048,
    [int]$MaxFreezeMs = 2500,
    [int]$MaxSaveFails = 0,
    [double]$MinMpConnectedRatio = 0.95,

    [switch]$EnableAsyncAutosave,
    [switch]$LaunchAfterStage,
    [switch]$AllowDirty,
    [switch]$ContinueOnFailure,
    [switch]$ForceIgnoreRigLock,
    [switch]$DryRun
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$RigLockPath = "C:\tmp\cw-rig-lock"
$MinDiskFreeGB = 40.0

function Resolve-PythonExe {
    if(-not [string]::IsNullOrWhiteSpace($Python)) { return $Python }
    foreach($name in @("python", "python3", "py")) {
        $cmd = Get-Command $name -ErrorAction SilentlyContinue
        if($cmd) { return $cmd.Source }
    }
    throw "Python not found on PATH."
}

function Assert-Preflight {
    if($DryRun) { return }
    # Enforce 40 GB C: free-space floor (standing rule 2026-12-02)
    $drive = Get-PSDrive -Name C -ErrorAction SilentlyContinue
    if($drive) {
        $freeGB = [math]::Round($drive.Free / 1GB, 2)
        if($freeGB -lt $MinDiskFreeGB) {
            throw "Blocked: C: drive has only $freeGB GB free (minimum $MinDiskFreeGB GB). Clean workspace/tmp before running hardware tests."
        }
    }
    # Respect shared Wii rig lock (HaloCEWii / CaveWii)
    if((Test-Path -LiteralPath $RigLockPath) -and (-not $ForceIgnoreRigLock)) {
        $ownerFile = Join-Path $RigLockPath "owner.txt"
        $ownerText = if(Test-Path -LiteralPath $ownerFile) { (Get-Content -Raw -LiteralPath $ownerFile).Trim() } else { "(unknown)" }
        if([string]::IsNullOrWhiteSpace($LockOwnerPrefix) -or (-not $ownerText.StartsWith($LockOwnerPrefix))) {
            throw "Blocked: $RigLockPath is currently held by '$ownerText'. Wait for it to finish (or pass -LockOwnerPrefix if you own this lock)."
        }
    }
}

function Get-SuiteJobs {
    param([string]$SuiteName)
    $jobs = New-Object System.Collections.Generic.List[hashtable]

    $asyncSet = @()
    if($EnableAsyncAutosave) {
        $asyncSet = @("experimental.g9_save_io_int=1")
    }

    if($SuiteName -in @("all", "quick_smoke")) {
        $jobs.Add(@{
            Suite = "quick_smoke"; Name = "heartbeat_selftest"; Profile = "heartbeat_selftest"
            Sets = @(); FailFast = 0; MinMem1 = 0; MinMem2Lg = 0; MaxFreeze = 0; MaxSaveFails = -1; MinConn = 0.0
            SoakMin = 0; SplitReturnGrade = $false; UseAutoload = $false; NeedsMp = $false
        })
        $jobs.Add(@{
            Suite = "quick_smoke"; Name = "watchdog_inject"; Profile = "watchdog_inject"
            Sets = @(); FailFast = 0; MinMem1 = 0; MinMem2Lg = 0; MaxFreeze = 0; MaxSaveFails = -1; MinConn = 0.0
            SoakMin = 0; SplitReturnGrade = $false; UseAutoload = $false; NeedsMp = $false
        })
        $jobs.Add(@{
            Suite = "quick_smoke"; Name = "redstone_clock_2m"; Profile = "redstone_clock_2m"
            Sets = @(); FailFast = $FailFastEngageSeconds; MinMem1 = $MinMem1FreeKb
            MinMem2Lg = $MinMem2LargestKb; MaxFreeze = $MaxFreezeMs; MaxSaveFails = $MaxSaveFails; MinConn = 0.0
            SoakMin = 0; SplitReturnGrade = $false; UseAutoload = $false; NeedsMp = $false
        })
    }

    if($SuiteName -in @("all", "survival_journey")) {
        $jobs.Add(@{
            Suite = "survival_journey"; Name = "new_player_journey"; Profile = "new_player_journey"
            Sets = @("experimental.local_splitscreen=0") + $asyncSet
            FailFast = $FailFastEngageSeconds; MinMem1 = $MinMem1FreeKb
            MinMem2Lg = $MinMem2LargestKb; MaxFreeze = $MaxFreezeMs; MaxSaveFails = $MaxSaveFails; MinConn = 0.0
            SoakMin = 0; SplitReturnGrade = $false; UseAutoload = $false; NeedsMp = $false
        })
        $jobs.Add(@{
            Suite = "survival_journey"; Name = "save_reload_3m"; Profile = "save_reload_3m"
            Sets = @("experimental.local_splitscreen=0") + $asyncSet
            FailFast = $FailFastEngageSeconds; MinMem1 = $MinMem1FreeKb
            MinMem2Lg = $MinMem2LargestKb; MaxFreeze = $MaxFreezeMs; MaxSaveFails = $MaxSaveFails; MinConn = 0.0
            SoakMin = 0; SplitReturnGrade = $false; UseAutoload = $true; NeedsMp = $false
        })
    }

    if($SuiteName -in @("all", "split_stress")) {
        $jobs.Add(@{
            Suite = "split_stress"; Name = "split_dims_6m"; Profile = "split_dims_6m"
            Sets = @("experimental.local_splitscreen=1", "lod.high_detail_radius=2", "debug.split_dims_order=1", "debug.split_dims_real_terrain=1") + $asyncSet
            FarViewDistance = 6; FarStorage = "voxel"
            FailFast = $SplitFailFastEngageSeconds; MinMem1 = $MinMem1FreeKb
            MinMem2Lg = $MinMem2LargestKb; MaxFreeze = $MaxFreezeMs; MaxSaveFails = $MaxSaveFails; MinConn = 0.0
            SoakMin = 0; SplitReturnGrade = $true; UseAutoload = $true; NeedsMp = $false
        })
        $jobs.Add(@{
            Suite = "split_stress"; Name = "split_play_8m"; Profile = "split_play_8m"
            Sets = @("experimental.local_splitscreen=1", "lod.high_detail_radius=2") + $asyncSet
            FarViewDistance = 6; FarStorage = "voxel"
            FailFast = $FailFastEngageSeconds; MinMem1 = $MinMem1FreeKb
            MinMem2Lg = $MinMem2LargestKb; MaxFreeze = $MaxFreezeMs; MaxSaveFails = $MaxSaveFails; MinConn = 0.0
            SoakMin = 0; SplitReturnGrade = $false; UseAutoload = $true; NeedsMp = $false
        })
        $jobs.Add(@{
            Suite = "split_stress"; Name = "split_guest_respawn_3m"; Profile = "split_guest_respawn_3m"
            Sets = @("experimental.local_splitscreen=1") + $asyncSet
            FailFast = $FailFastEngageSeconds; MinMem1 = $MinMem1FreeKb
            MinMem2Lg = $MinMem2LargestKb; MaxFreeze = $MaxFreezeMs; MaxSaveFails = $MaxSaveFails; MinConn = 0.0
            SoakMin = 0; SplitReturnGrade = $false; UseAutoload = $false; NeedsMp = $false
        })
    }

    if($SuiteName -in @("all", "mp_real")) {
        $jobs.Add(@{
            Suite = "mp_real"; Name = "mp_play_10m"; Profile = "mp_play_10m"
            Sets = @("experimental.local_splitscreen=0")
            FailFast = $FailFastEngageSeconds; MinMem1 = $MinMem1FreeKb
            MinMem2Lg = $MinMem2LargestKb; MaxFreeze = $MaxFreezeMs; MaxSaveFails = -1; MinConn = 0.0
            SoakMin = 0; SplitReturnGrade = $false; UseAutoload = $false; NeedsMp = $true
        })
        $jobs.Add(@{
            Suite = "mp_real"; Name = "mp_pause_menu_3m"; Profile = "mp_pause_menu_3m"
            Sets = @("experimental.local_splitscreen=0")
            FailFast = $FailFastEngageSeconds; MinMem1 = $MinMem1FreeKb
            MinMem2Lg = $MinMem2LargestKb; MaxFreeze = $MaxFreezeMs; MaxSaveFails = -1; MinConn = $MinMpConnectedRatio
            SoakMin = 0; SplitReturnGrade = $false; UseAutoload = $false; NeedsMp = $true
        })
    }

    if($SuiteName -in @("all", "soak_30m")) {
        $jobs.Add(@{
            Suite = "soak_30m"; Name = "far_walk_${SoakMinutes}m_soak"; Profile = "far_walk_6m"
            Sets = @("experimental.local_splitscreen=0", "game.difficulty=0") + $asyncSet
            FailFast = $FailFastEngageSeconds; MinMem1 = $MinMem1FreeKb
            MinMem2Lg = $MinMem2LargestKb; MaxFreeze = $MaxFreezeMs; MaxSaveFails = $MaxSaveFails; MinConn = 0.0
            SoakMin = $SoakMinutes; SplitReturnGrade = $false; UseAutoload = $false; NeedsMp = $false
        })
        $jobs.Add(@{
            Suite = "soak_30m"; Name = "perf_stress_5m_normal"; Profile = "perf_stress_5m"
            Sets = @("experimental.local_splitscreen=0", "game.difficulty=2") + $asyncSet
            FailFast = $FailFastEngageSeconds; MinMem1 = $MinMem1FreeKb
            MinMem2Lg = $MinMem2LargestKb; MaxFreeze = $MaxFreezeMs; MaxSaveFails = $MaxSaveFails; MinConn = 0.0
            SoakMin = 0; SplitReturnGrade = $false; UseAutoload = $false; NeedsMp = $false
        })
    }

    return $jobs
}

function Format-Val {
    param($Value, [string]$Suffix = "")
    if($null -eq $Value -or "$Value" -eq "") { return "-" }
    return "$Value$Suffix"
}

function Read-ScorecardRow {
    param(
        [hashtable]$Job,
        [string]$RunDir,
        [int]$ExitCode,
        [string]$ReturnGradeStatus = "-"
    )
    $passFile = Join-Path $RunDir "PASS.json"
    $failFile = Join-Path $RunDir "FAIL.json"
    $artifact = $null
    if($ExitCode -eq 0 -and (Test-Path -LiteralPath $passFile)) {
        $artifact = Get-Content -Raw -LiteralPath $passFile | ConvertFrom-Json
    } elseif(Test-Path -LiteralPath $failFile) {
        $artifact = Get-Content -Raw -LiteralPath $failFile | ConvertFrom-Json
    } elseif(Test-Path -LiteralPath $passFile) {
        $artifact = Get-Content -Raw -LiteralPath $passFile | ConvertFrom-Json
    }

    # Audit 2026-12-04 §1.4: a nonzero runner exit code or missing artifact
    # must NEVER score PASS, even if a stale PASS.json sits in RunDir.
    $verdict = if($null -ne $artifact -and -not [string]::IsNullOrWhiteSpace([string]$artifact.status)) {
        [string]$artifact.status
    } else {
        "FAIL"
    }
    $fclass = if($null -ne $artifact -and $artifact.failure_class) { [string]$artifact.failure_class } else { "" }
    if($null -eq $artifact -and -not $fclass) {
        $fclass = if($ExitCode -ne 0) { "runner_exit_$ExitCode" } else { "missing_artifact" }
    }
    if($ExitCode -ne 0 -and $verdict -eq "PASS") {
        $verdict = "FAIL"
        if(-not $fclass) { $fclass = "runner_exit_$ExitCode" }
    }
    if($fclass -eq "setup_not_engaged") { $verdict = "SETUP_FAIL" }
    if($ReturnGradeStatus -eq "FAIL" -and $verdict -eq "PASS") { $verdict = "FAIL(RETURN)" }

    $sh = if($null -ne $artifact) { $artifact.stress_health } else { $null }
    return [PSCustomObject]@{
        Suite         = $Job.Suite
        Profile       = $Job.Name
        Verdict       = $verdict
        FailureClass  = if($fclass) { $fclass } else { "-" }
        Mem1Min       = Format-Val ($sh.mem1_free_min_kb) "K"
        Mem2Largest   = Format-Val ($sh.mem2_carve_largest_min_kb) "K"
        LongestFreeze = Format-Val ($sh.longest_freeze_ms) "ms"
        FrameP95P99   = if($null -ne $sh -and $null -ne $sh.post_load_frame_p95_ms) { "$($sh.post_load_frame_p95_ms)/$($sh.post_load_frame_p99_ms)ms" } else { "-" }
        SaveFails     = Format-Val ($sh.save_fail_max)
        OOMs          = Format-Val ($sh.oom_max)
        Refusals      = Format-Val ($sh.admit_refusal_count)
        ReturnGrade   = $ReturnGradeStatus
        RunDir        = $RunDir
    }
}

Assert-Preflight

$stamp = Get-Date -Format "MMdd_HHmm"
if([string]::IsNullOrWhiteSpace($RunIdPrefix)) {
    $RunIdPrefix = "ms_$stamp"
}
if([string]::IsNullOrWhiteSpace($OutRoot)) {
    $OutRoot = Join-Path $RepoRoot "tmp\wii_runs\$RunIdPrefix"
}

$jobs = Get-SuiteJobs -SuiteName $Suite
# Enforce <=63-char Wii RunId limit (GEMINI-RIG-GUIDE Rule 3; reserve 12 chars for _s<seed>)
$checkIdx = 0
foreach($job in $jobs) {
    $checkIdx++
    $candId = "${RunIdPrefix}_${checkIdx}_$($job.Name)"
    if($candId.Length -gt 51) {
        throw "RunId '$candId' is $($candId.Length) chars (max 51 before _s<seed> suffix so total stays <= 63). Pass a shorter -RunIdPrefix."
    }
}
$pythonExe = Resolve-PythonExe
$stagedRunner = Join-Path $RepoRoot "tools\run_staged_wii_hardware.ps1"
$returnGrader = Join-Path $RepoRoot "tools\split_dims_return_grade.py"
$psExe = (Get-Command powershell, pwsh -ErrorAction SilentlyContinue | Select-Object -First 1).Source

Write-Host "=== CaveWii Master Stress Runner ===" -ForegroundColor Cyan
Write-Host "Suite: $Suite ($($jobs.Count) run(s)) | WiiHost: $WiiHost | Seed: $Seed | AsyncAutosave: $EnableAsyncAutosave"
Write-Host "OutRoot: $OutRoot"
Write-Host "Gates: fail-fast=${FailFastEngageSeconds}s (split=${SplitFailFastEngageSeconds}s), MEM1>=${MinMem1FreeKb}K, MEM2-largest>=${MinMem2LargestKb}K, freeze<=${MaxFreezeMs}ms, save_fails<=${MaxSaveFails}"
Write-Host ""

if($DryRun) {
    $idx = 0
    foreach($job in $jobs) {
        $idx++
        $runId = "${RunIdPrefix}_${idx}_$($job.Name)"
        $runDir = Join-Path $OutRoot $runId
        $setsTxt = if($job.Sets.Count -gt 0) { $job.Sets -join "," } else { "(none)" }
        Write-Host ("[DRY-RUN {0}/{1}] suite={2} profile={3} soak={4}m failfast={5}s mem1>={6}K mem2lg>={7}K freeze<={8}ms savefail<={9} sets=[{10}] return_grade={11}" -f `
            $idx, $jobs.Count, $job.Suite, $job.Profile, $job.SoakMin, $job.FailFast, $job.MinMem1, $job.MinMem2Lg, $job.MaxFreeze, $job.MaxSaveFails, $setsTxt, $job.SplitReturnGrade)
        Write-Host "              run_id=$runId out=$runDir"
    }
    Write-Host ""
    Write-Host "[DRY-RUN] Plan validated cleanly. No hardware touched." -ForegroundColor Green
    exit 0
}

New-Item -ItemType Directory -Force -Path $OutRoot | Out-Null

$rows = New-Object System.Collections.Generic.List[object]
$anyFailed = $false
$idx = 0

function Ensure-StageServer {
    param([string]$TargetHost, [int]$Port)
    $stageOpen = (Test-NetConnection $TargetHost -Port $Port -WarningAction SilentlyContinue).TcpTestSucceeded
    if($stageOpen) { return }
    $hbcOpen = (Test-NetConnection $TargetHost -Port 4299 -WarningAction SilentlyContinue).TcpTestSucceeded
    $stageDol = Join-Path $RepoRoot "tools\wii_stage_server\wii_stage_server.dol"
    $wiiload = "C:\msys64\opt\devkitpro\tools\bin\wiiload.exe"
    if($hbcOpen -and (Test-Path -LiteralPath $stageDol) -and (Test-Path -LiteralPath $wiiload)) {
        Write-Host "[master] HBC 4299 open; launching Stage Server (wii_stage_server.dol) via wiiload..." -ForegroundColor Cyan
        $env:WIILOAD = "tcp:$TargetHost"
        & $wiiload $stageDol | Out-Null
        Start-Sleep -Seconds 3
    }
}

foreach($job in $jobs) {
    $idx++
    $runId = "${RunIdPrefix}_${idx}_$($job.Name)"
    $runDir = Join-Path $OutRoot $runId
    Write-Host ("--- [{0}/{1}] {2} ({3}) ---" -f $idx, $jobs.Count, $job.Name, $job.Suite) -ForegroundColor Yellow

    Ensure-StageServer -TargetHost $WiiHost -Port $StagePort

    $cmdArgs = @(
        "-NoProfile", "-ExecutionPolicy", "Bypass",
        "-File", $stagedRunner,
        "-WiiHost", $WiiHost,
        "-Profile", $job.Profile,
        "-RunId", $runId,
        "-OutRoot", $runDir,
        "-StagePort", "$StagePort",
        "-TelemetryPort", "$TelemetryPort",
        "-Python", $pythonExe
    )
    if(-not [string]::IsNullOrWhiteSpace($DolPath)) { $cmdArgs += @("-DolPath", $DolPath) }
    if(-not [string]::IsNullOrWhiteSpace($ExpectedBuild)) { $cmdArgs += @("-ExpectedBuild", $ExpectedBuild) }
    if(-not [string]::IsNullOrWhiteSpace($Seed)) { $cmdArgs += @("-Seed", $Seed) }
    if(-not [string]::IsNullOrWhiteSpace($StageToken)) { $cmdArgs += @("-StageToken", $StageToken) }
    if($LaunchAfterStage) { $cmdArgs += "-LaunchAfterStage" }
    if($AllowDirty) { $cmdArgs += "-AllowDirty" }
    if($job.FarViewDistance) { $cmdArgs += @("-FarViewDistance", "$($job.FarViewDistance)") }
    if($job.FarStorage) { $cmdArgs += @("-FarStorage", "$($job.FarStorage)") }
    if($job.SoakMin -gt 0) { $cmdArgs += @("-SoakMinutes", "$($job.SoakMin)") }
    if($job.UseAutoload -and -not [string]::IsNullOrWhiteSpace($AutoloadName)) {
        $cmdArgs += @("-AutoloadName", $AutoloadName)
    }
    if($job.NeedsMp -and -not [string]::IsNullOrWhiteSpace($MpEndpoint)) {
        $cmdArgs += @("-MpEndpoint", $MpEndpoint)
    }
    if($job.Sets.Count -gt 0) {
        $cmdArgs += @("-Set", ($job.Sets -join ","))
    }
    if($job.FailFast -gt 0) { $cmdArgs += @("-FailFastEngageSeconds", "$($job.FailFast)") }
    if($job.MinMem1 -gt 0) { $cmdArgs += @("-MinMem1FreeKb", "$($job.MinMem1)") }
    if($job.MinMem2Lg -gt 0) { $cmdArgs += @("-MinMem2LargestKb", "$($job.MinMem2Lg)") }
    if($job.MaxFreeze -gt 0) { $cmdArgs += @("-MaxFreezeMs", "$($job.MaxFreeze)") }
    if($job.MaxSaveFails -ge 0) { $cmdArgs += @("-MaxSaveFails", "$($job.MaxSaveFails)") }
    if($job.MinConn -gt 0.0) { $cmdArgs += @("-MinConnectedRatio", "$($job.MinConn)") }

    & $psExe @cmdArgs
    $exitCode = $LASTEXITCODE

    $returnStatus = "-"
    if($job.SplitReturnGrade -and (Test-Path -LiteralPath (Join-Path $runDir "telemetry.ndjson"))) {
        & $pythonExe $returnGrader $runDir --flow order1
        if($LASTEXITCODE -eq 0) {
            $returnStatus = "PASS"
        } else {
            $returnStatus = "FAIL"
            $exitCode = 1
        }
    }

    $row = Read-ScorecardRow -Job $job -RunDir $runDir -ExitCode $exitCode -ReturnGradeStatus $returnStatus
    $rows.Add($row)
    if($row.Verdict -ne "PASS") {
        $anyFailed = $true
        if(-not $ContinueOnFailure) {
            Write-Warning "Stopping suite early after $($job.Name) verdict=$($row.Verdict) (use -ContinueOnFailure to keep going)."
            break
        }
    }
}

Write-Host ""
Write-Host "=== MASTER STRESS SCORECARD ===" -ForegroundColor Cyan
$rows | Format-Table Suite, Profile, Verdict, FailureClass, Mem1Min, Mem2Largest, LongestFreeze, FrameP95P99, SaveFails, OOMs, Refusals, ReturnGrade -AutoSize

$scorecardPath = Join-Path $OutRoot "master_scorecard.json"
$rows | ConvertTo-Json -Depth 4 | Set-Content -Encoding UTF8 -LiteralPath $scorecardPath
Write-Host "Saved scorecard: $scorecardPath"

if($anyFailed) { exit 1 }
exit 0
