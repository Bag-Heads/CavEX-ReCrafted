# Dot-sourced by both runners; explicit saves steps exit before staging/launch.
function Invoke-NpjCardStep {
    param([string]$Step, [string]$SavesPath, [string]$RunId,
          [string]$OutRoot, [string]$Python, [string]$Profile,
          [switch]$RemoteSaves, [string]$WiiHost)
    if($Profile -ne 'new_player_journey') {
        if($Step -ne 'run' -or $SavesPath -or $RemoteSaves) { throw 'Journey card steps require new_player_journey' }
        return
    }
    $py = if($Python) { $Python } else { (Get-Command python -ErrorAction Stop).Source }
    $phase = if($Step -eq 'run') { 'check' } else { $Step }
    $cardArgs = @((Join-Path $PSScriptRoot 'new_player_card.py'), $phase,
        '--backup', (Join-Path $OutRoot 'journey_saves'), '--run-id', $RunId)
    if($RemoteSaves) {
        if($SavesPath -or -not $WiiHost) { throw '-RemoteSaves requires -WiiHost and excludes -JourneySavesPath' }
        $cardArgs += @('--remote', $WiiHost)
    } elseif($Step -ne 'run') {
        if(-not $SavesPath) { throw 'Offline snapshot/restore requires -JourneySavesPath pointing to this card saves/; stop the console first' }
        $cardArgs += @('--saves', $SavesPath)
    }
    if($Step -eq 'restore') { $cardArgs += @('--tape', (Join-Path $OutRoot 'telemetry.ndjson')) }
    & $py @cardArgs
    if($LASTEXITCODE -ne 0) { throw "Journey card $phase failed; preserve the snapshot and repair the named mismatch" }
    if($Step -eq 'run') {
        Write-Host '[journey-card] snapshot verified; after stopping the console, run -JourneyCardStep restore on this same RunId/OutRoot. Acceptance requires journey_saves/restored.json.'
    }
}

function Assert-NpjJourneyOptions {
    param([string]$Profile, [string[]]$Journey)
    $jar = ''
    $cancel = $false
    $world = ''
    $allowTutorial = $false
    foreach($option in ($Journey -join ',').Split(',')) {
        if(-not $option) { continue }
        $valid = $false
        # Keep in step with hw_run.c's --cw-npj parser: one visible ASCII FAT
        # leaf (npj_open_world[96]), then last-option-wins Tutorial permission.
        if($option.StartsWith('world=open:', [StringComparison]::Ordinal)) {
            $name = $option.Substring(11)
            $valid = $name.Length -gt 0 -and $name.Length -lt 96 -and
                -not $name.StartsWith('.') -and -not $name.EndsWith('.') -and -not $name.EndsWith(' ')
            foreach($c in $name.ToCharArray()) {
                if([int]$c -lt 32 -or [int]$c -gt 126 -or '/\:*?"<>|,'.Contains([string]$c)) { $valid = $false }
            }
            if($valid) { $world = $name }
        } elseif($option -cmatch '\A(jar=(present|absent)|world=(tutorial|new)|power_quit=[01]|dupe_check=(painting|record)|expect_recovery=[01]|allow_tutorial=[01])\z') {
            $valid = $true
            if($option.StartsWith('jar=')) { $jar = $option }
            if($option.StartsWith('world=')) { $world = '' }
            if($option.StartsWith('allow_tutorial=')) { $allowTutorial = $option -ceq 'allow_tutorial=1' }
        } elseif($option -cmatch '\A(cancel_at|play_seconds)=([ \t\n\r\f\v]*[+-]?[0-9]+)\z') {
            # strtol accepts a sign, leading C whitespace and zero padding.
            $number = 0L
            if([long]::TryParse($Matches[2], [Globalization.NumberStyles]::Integer,
                [Globalization.CultureInfo]::InvariantCulture, [ref]$number)) {
                $isCancel = $Matches[1] -ceq 'cancel_at'
                $valid = if($isCancel) { $number -ge 0 -and $number -le 99 } else { $number -ge 60 -and $number -le 300 }
                if($valid -and $isCancel) { $cancel = $true }
            }
        }
        if($Profile -cne 'new_player_journey' -or -not $valid) {
            throw "Invalid -Journey: $option"
        }
    }
    if($Profile -ceq 'new_player_journey' -and (-not $jar -or ($cancel -and $jar -cne 'jar=present'))) {
        throw 'new_player_journey requires jar=present|absent; cancel_at requires jar=present'
    }
    if(-not $allowTutorial -and $world.ToLowerInvariant() -cin @('cavex tutorial', 'cavewii tutorial')) {
        throw 'journey Tutorial directory requires allow_tutorial=1'
    }
}
