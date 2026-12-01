# Offline validation shared by staging and both collectors. Defaults stay local.
function Assert-SoakOptions {
 param([string]$Profile, [int]$Minutes, [switch]$ServiceDiagnostic)
 if($Minutes -eq 0) { return }
 if($Minutes -lt 11 -or $Minutes -gt 180 -or $Profile -notin @(
  'far_walk_6m','split_anchor_6m','split_dims_6m','mp_lan_walk_10m','perf_stress_5m','save_reload_3m')) {
  throw '-SoakMinutes requires 11..180 and a supported soak profile'
 }
 if($ServiceDiagnostic) { throw '-SoakMinutes and -ServiceDiagnostic are separate run modes' }
 if($Profile -eq 'save_reload_3m' -and $Minutes -lt 60) {
  throw 'The 50-world switch soak requires at least 60 minutes'
 }
}
function Get-SoakDuration {
 param([int]$Minutes, [int]$DefaultSeconds)
 if($Minutes) { return $Minutes * 60 }
 return $DefaultSeconds
}

# Route paths are local on the stage tools, but REMOTE and already present on
# the card for direct wiiload. Never probe the console from this preflight.
function Get-SoakRouteOptions {
 param([string]$Profile, [int]$Minutes, [string]$Prefix, [string]$Seed,
  [string[]]$Overrides = @(), [switch]$RemoteOnly)
 Assert-SoakOptions -Profile $Profile -Minutes $Minutes
 $walking = $Minutes -gt 0 -and $Profile -in @(
  'far_walk_6m','split_anchor_6m','split_dims_6m','mp_lan_walk_10m')
 if(-not $walking) {
  if($Prefix) { throw '-SoakRoutePrefix requires a walking soak profile with -SoakMinutes' }
  return [pscustomobject]@{ Enabled = $false; Seed = $Seed }
 }
 if([string]::IsNullOrWhiteSpace($Prefix)) {
  throw 'Walking soaks require -SoakRoutePrefix (planned route files; direct wiiload requires a remote pre-staged prefix)'
 }
 $parsedSeed = 0L
 if([string]::IsNullOrWhiteSpace($Seed)) { $Seed = '12345' }
 if(-not [long]::TryParse($Seed, [ref]$parsedSeed)) { throw 'Walking soak -Seed must be a signed 64-bit integer' }
 foreach($option in (($Overrides -join ',').Split(','))) {
  if($option.Trim() -match '^debug\.superflat(?:_int)?\s*=' -and
     $option.Trim() -notmatch '^debug\.superflat(?:_int)?=\+?0+$') {
   throw 'Walking soak routes require non-superflat generated terrain'
  }
 }
 if($RemoteOnly) {
  if($Prefix.Length -gt 180 -or $Prefix -cnotmatch '^(sd|usb):/apps/[A-Za-z0-9_/-]+$' -or
     $Prefix -match '//') {
   throw 'Direct -SoakRoutePrefix must be a whitespace-free pre-staged sd:/apps/... or usb:/apps/... prefix'
  }
 }
 return [pscustomobject]@{ Enabled = $true; Seed = $parsedSeed.ToString([Globalization.CultureInfo]::InvariantCulture) }
}

function ConvertFrom-SoakWorldHex {
 param([string]$Hex, [int]$Maximum)
 if($Hex.Length -eq 0 -or $Hex.Length -gt 2*$Maximum -or $Hex.Length%2 -or $Hex -cnotmatch '^[0-9a-f]+$') {
  throw 'Invalid world companion lowercase hex field'
 }
 $bytes = [byte[]]::new($Hex.Length/2)
 for($i=0; $i -lt $bytes.Length; $i++) { $bytes[$i] = [Convert]::ToByte($Hex.Substring(2*$i,2),16) }
 $utf8 = [Text.UTF8Encoding]::new($false,$true)
 return $utf8.GetString($bytes)
}

function Assert-SoakWorldComponent {
 param([string]$Name, [switch]$Leaf)
 if($Name.Length -eq 0 -or $Name -in @('.','..') -or $Name -match '[. ]$' -or
    $Name -match '[\x00-\x1f\x7f/\\:<>"|?*]' -or
    $Name -match '^(?i:CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(?:\.|$)') {
  throw 'Unsafe world companion name'
 }
 if(-not $Leaf -and ($Name.Length -gt 255 -or $Name -cnotmatch '^[A-Za-z0-9_.-]+$')) {
  throw 'World payload names require portable ASCII components'
 }
}

function Get-SoakWorldPlan {
 param([string]$Prefix, [string]$RemotePrefix, [string]$Build, [string]$Seed,
  [string]$AutoloadName, [object[]]$Routes)
 Assert-SoakWorldComponent -Name $AutoloadName -Leaf
 if([Text.Encoding]::UTF8.GetByteCount($AutoloadName) -gt 63) { throw 'Selected world leaf exceeds63 UTF8bytes' }
 $path = [IO.Path]::GetFullPath("$Prefix.world")
 if(-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing named-save world companion: $path" }
 if((Get-Item -LiteralPath $path).Length -gt 8388608) { throw 'World companion exceeds8MiB' }
 $bytes = [IO.File]::ReadAllBytes($path)
 if($bytes.Length -gt 8388608) { throw 'World companion exceeds8MiB' }
 $ascii = [Text.Encoding]::GetEncoding('us-ascii',[Text.EncoderFallback]::ExceptionFallback,[Text.DecoderFallback]::ExceptionFallback)
 $text = $ascii.GetString($bytes)
 if($text -match '[^\x09-\x0d\x20-\x7e]') { throw 'World companion must be ASCII tokens' }
 # Never materialize millions of Match objects from an8MiB hostile stream.
 $tokens = [Collections.Generic.List[Text.RegularExpressions.Match]]::new()
 $match = [regex]::Match($text,'\S+')
 while($match.Success) {
  if($tokens.Count -ge 12299) { throw 'World companion exceeds bounded token count' }
  $tokens.Add($match)
  $match = $match.NextMatch()
 }
 if($tokens.Count -lt 7) { throw 'Truncated world companion' }
 $worldSeed = 0L; $actors = 0; $count = 0
 if($tokens[0].Value -cne 'CWSOAK_WORLD' -or $tokens[1].Value -cne '1' -or
    $tokens[2].Value -cne $Build -or $tokens[3].Length -gt 31 -or $tokens[3].Value -cnotmatch '^[+-]?[0-9]+$' -or
    -not [long]::TryParse($tokens[3].Value,[ref]$worldSeed) -or $worldSeed.ToString() -cne $Seed -or
    $tokens[5].Length -gt 31 -or $tokens[5].Value -cnotmatch '^[0-9]+$' -or -not [int]::TryParse($tokens[5].Value,[ref]$actors) -or
    $actors -ne $Routes.Count -or $actors -lt 1 -or $actors -gt 2 -or
    $tokens[6].Length -gt 31 -or $tokens[6].Value -cnotmatch '^[0-9]+$' -or -not [int]::TryParse($tokens[6].Value,[ref]$count) -or
    $count -lt 1 -or $count -gt 4096 -or $tokens.Count -ne 7+2*$actors+3*$count) {
  throw 'World companion build/seed/count/trailing identity mismatch'
 }
 $leaf = ConvertFrom-SoakWorldHex -Hex $tokens[4].Value -Maximum 63
 Assert-SoakWorldComponent -Name $leaf -Leaf
 if($leaf -cne $AutoloadName) { throw 'World companion selected directory mismatch' }
 $sha = [Security.Cryptography.SHA256]::Create()
 try {
  for($actor=0; $actor -lt $actors; $actor++) {
   $at = 7+2*$actor
   $expected = [BitConverter]::ToString($sha.ComputeHash([byte[]]($Routes[$actor].Bytes))).Replace('-','').ToLowerInvariant()
   if($tokens[$at].Value -cne "$actor" -or $tokens[$at+1].Value -cne $expected) {
    throw 'World companion actor route payload mismatch'
   }
  }
 } finally { $sha.Dispose() }
 $previous = ''
 $nodes = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::Ordinal)
 for($i=0; $i -lt $count; $i++) {
  $at = 7+2*$actors+3*$i
  $relative = ConvertFrom-SoakWorldHex -Hex $tokens[$at].Value -Maximum 511
  $components = $relative.Split('/')
  if($components.Count -gt 33) { throw 'World payload exceeds32 directory levels' }
  foreach($component in $components) { Assert-SoakWorldComponent -Name $component }
  $node = ''
  for($part=0; $part -lt $components.Count; $part++) {
   $node += $components[$part]
   $nodeKey = $node.ToLowerInvariant()
   $kind = if($part -lt $components.Count-1) { 'directory:' } else { 'file:' }
   if($nodes.ContainsKey($nodeKey)) {
    if($nodes[$nodeKey] -cne ($kind+$node)) { throw 'World payload directory case/type alias mismatch' }
   } else {
    if($nodes.Count -ge 8192) { throw 'World manifest requires more than8192 tree entries' }
    $nodes.Add($nodeKey,$kind+$node)
   }
   $node += '/'
  }
  $key = $relative.ToLowerInvariant()
  if($i -gt 0 -and [string]::CompareOrdinal($previous,$key) -ge 0) { throw 'World payload order/duplicate/case alias mismatch' }
  $previous = $key
  $size = [uint64]0
  if($tokens[$at+1].Length -gt 23 -or $tokens[$at+1].Value -cnotmatch '^[0-9]+$' -or
     -not [uint64]::TryParse($tokens[$at+1].Value,[ref]$size) -or
     $tokens[$at+2].Value -cnotmatch '^[0-9a-f]{64}$') { throw 'World payload size/hash mismatch' }
 }
 return [pscustomobject]@{ LocalPath=$path; Bytes=$bytes; RemotePath="$RemotePrefix.world" }
}

function Get-SoakRoutePlan {
 param([string]$Profile, [int]$Minutes, [string]$Prefix, [string]$Seed,
  [string]$DolPath, [string]$RemotePrefix, [string[]]$Overrides = @(), [string]$AutoloadName = '')
 $options = Get-SoakRouteOptions -Profile $Profile -Minutes $Minutes -Prefix $Prefix -Seed $Seed -Overrides $Overrides
 if(-not $options.Enabled) { return $null }
 if(-not (Test-Path -LiteralPath $DolPath -PathType Leaf)) { throw 'Walking soak route preflight requires the local DOL' }
 $dolBytes = [IO.File]::ReadAllBytes($DolPath)
 $dolText = [Text.Encoding]::ASCII.GetString($dolBytes)
 $buildIds = @([regex]::Matches($dolText,
  'CaveWii \(impl\. B1\.7\.3\) ([A-Za-z0-9_+.-]{1,95})(?=\x00|\r|\n|$)') |
  ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
 if($buildIds.Count -ne 1) { throw 'Walking soak DOL must contain exactly one distinct embedded build stamp' }
 $files = @()
 $actors = if($Profile -in @('split_anchor_6m','split_dims_6m')) { @(0,1) } else { @(0) }
 foreach($actor in $actors) {
  $path = [IO.Path]::GetFullPath("$Prefix.p$actor.route")
  if(-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing planned soak route: $path" }
  $length = (Get-Item -LiteralPath $path).Length
  if($length -gt 6400256) { throw "Oversized planned soak route: $path" }
  $routeBytes = [IO.File]::ReadAllBytes($path)
  $length = $routeBytes.Length
  if($length -gt 6400256) { throw "Oversized planned soak route: $path" }
  $ascii = [Text.Encoding]::GetEncoding('us-ascii', [Text.EncoderFallback]::ExceptionFallback, [Text.DecoderFallback]::ExceptionFallback)
  $routeText = $ascii.GetString($routeBytes)
  if($routeText -match '[^\x09\x0a\x0d\x20-\x7e]') { throw "Soak route must be ASCII text: $path" }
  $lines = $routeText -split "`n",2
  $firstLine = $lines[0].TrimEnd("`r")
  $h = @([regex]::Split($firstLine.Trim(), '\s+', 9) | Where-Object { $_ })
  $dim = if($actor -eq 1 -and $Profile -eq 'split_dims_6m') { '-1' } else { '0' }
  $headerSeed = 0L
  $count = 0
  $duration = 0
  if($h.Count -ne 8 -or $h[0] -cne 'CWSOAK_ROUTE' -or $h[1] -cne '1' -or
     $h[2] -cnotmatch '^[A-Za-z0-9_+.-]{1,95}$' -or
     $h[3].Length -gt 31 -or -not [long]::TryParse($h[3], [ref]$headerSeed) -or $headerSeed.ToString() -cne $options.Seed -or
     $h[4] -cne "$actor" -or $h[5] -cne $dim -or
     $h[6].Length -gt 31 -or -not [int]::TryParse($h[6], [ref]$duration) -or $duration -ne $Minutes*60 -or
     $h[7].Length -gt 31 -or -not [int]::TryParse($h[7], [ref]$count) -or $count -lt 2 -or $count -gt 100000 -or
     $length -gt $count*64+256) {
   throw "Soak route header identity/duration/seed/actor/dimension mismatch: $path"
  }
  if($h[2] -cne $buildIds[0]) { throw "Soak route build stamp absent from staged DOL: $path" }
  # Admit the entire bounded body before publishing any bytes or contacting
  # the console. TryParse prevents overflow before coordinate arithmetic.
  $body = if($lines.Count -gt 1) { $lines[1] } else { '' }
  $tokens = [Collections.Generic.List[Text.RegularExpressions.Match]]::new()
  $match = [regex]::Match($body,'\S+')
  while($match.Success) {
   if($tokens.Count -ge $count*3+2) { throw "Soak route extra waypoint tokens: $path" }
   $tokens.Add($match)
   $match = $match.NextMatch()
  }
  # soak_waypoint_open accepts precisely LOOP_START <index> after a Nether
  # route's points. R5 S3/B4 uses that closed suffix; validate it, never drop it.
  $loopStart = -1
  if($tokens.Count -ne $count*3) {
   if($dim -ne '-1' -or $count -lt 4 -or $tokens.Count -ne $count*3+2 -or
      $tokens[$count*3].Value -cne 'LOOP_START' -or
      $tokens[$count*3+1].Length -gt 31 -or $tokens[$count*3+1].Value -cnotmatch '^[+-]?[0-9]+$' -or
      -not [int]::TryParse($tokens[$count*3+1].Value,[ref]$loopStart) -or
      $loopStart -lt 1 -or $loopStart -gt $count-3) {
    throw "Soak route waypoint count/trailing data mismatch: $path"
   }
  }
  $loopPoint = $null
  $previousX = 0; $previousY = 0; $previousZ = 0
  for($i = 0; $i -lt $count; $i++) {
   $point = @(0,0,0)
   for($axis = 0; $axis -lt 3; $axis++) {
    $token = $tokens[$i*3+$axis]
    $number = 0
    if($token.Length -gt 11 -or $token.Value -cnotmatch '^[+-]?[0-9]+$' -or
       -not [int]::TryParse($token.Value, [ref]$number)) {
     throw "Soak route noninteger/overflow waypoint: $path"
    }
    $point[$axis] = $number
   }
   $x = $point[0]; $y = $point[1]; $z = $point[2]
   if($i -eq $loopStart) { $loopPoint = @($x,$y,$z) }
   if($x -lt -30000000 -or $x -gt 30000000 -or $z -lt -30000000 -or $z -gt 30000000 -or
      $y -lt 1 -or $y -gt 124) { throw "Soak route waypoint outside world bounds: $path" }
   if($i -gt 0 -and ([math]::Abs([long]$x-$previousX)+[math]::Abs([long]$z-$previousZ) -ne 1 -or
      $y-$previousY -gt 1 -or $y-$previousY -lt -3)) {
    throw "Soak route discontinuous/unsafe waypoint edge: $path"
   }
   $previousX = $x; $previousY = $y; $previousZ = $z
  }
  if($loopStart -ge 0 -and ($x -ne $loopPoint[0] -or $y -ne $loopPoint[1] -or $z -ne $loopPoint[2])) {
   throw "Soak route open loop suffix: $path"
  }
  $files += [pscustomobject]@{ LocalPath = $path; Bytes = $routeBytes; RemotePath = "$RemotePrefix.p$actor.route" }
 }
 $world = Get-SoakWorldPlan -Prefix $Prefix -RemotePrefix $RemotePrefix -Build $buildIds[0] -Seed $options.Seed -AutoloadName $AutoloadName -Routes $files
 $files += $world
 return [pscustomobject]@{ Seed = $options.Seed; Build = $buildIds[0]; DolBytes = $dolBytes; RemotePrefix = $RemotePrefix; Files = $files }
}

function Save-SoakRouteSnapshot {
 param([object]$Plan, [string]$Directory)
 # The collector crosses a child-process boundary after initial admission.
 # Persist its already checked bytes once; the child never rereads originals.
 if(Test-Path -LiteralPath $Directory) { throw 'Admitted soak snapshot directory must be new' }
 $null = New-Item -ItemType Directory -Path $Directory -ErrorAction Stop
 $prefix = Join-Path $Directory 'planned'
 $dol = Join-Path $Directory 'boot.dol'
 $outputs = @([pscustomobject]@{ Path=$dol; Bytes=$Plan.DolBytes })
 foreach($file in $Plan.Files) {
  $suffix = $file.RemotePath.Substring($Plan.RemotePrefix.Length)
  if($suffix -cnotmatch '^\.(p[01]\.route|world)$') { throw 'Unexpected admitted companion suffix' }
  $outputs += [pscustomobject]@{ Path="$prefix$suffix"; Bytes=$file.Bytes }
 }
 foreach($file in $outputs) {
  $stream = [IO.File]::Open($file.Path,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
  try { $stream.Write($file.Bytes,0,$file.Bytes.Length); $stream.Flush($true) } finally { $stream.Dispose() }
 }
 return [pscustomobject]@{ Prefix=$prefix; DolPath=$dol }
}
