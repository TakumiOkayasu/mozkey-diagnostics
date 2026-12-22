$ErrorActionPreference = 'Stop'
& "$PSScriptRoot/../tests/Test-EncryptedArchive.ps1"
$root = Join-Path $env:LOCALAPPDATA 'MozkeyDiagnostics'
$before = @(Get-ChildItem $root -Directory -ErrorAction SilentlyContinue | ForEach-Object FullName)
$process = Start-Process -FilePath ./MozkeyDiagnostics.exe -ArgumentList '--self-test' -Wait -PassThru
if ($process.ExitCode) { throw "ETW rotation failed ($($process.ExitCode))." }
$created = @(Get-ChildItem $root -Directory | Where-Object { $_.Name -ne 'private' -and $_.FullName -notin $before })
if ($created.Count -ne 2) { throw 'Expected a failure and a recovery capture.' }
$results = foreach ($dir in $created) {
  $path = $dir.FullName
  $private = Join-Path $root 'private' $dir.Name
  if (@(Get-ChildItem -LiteralPath $private -File).Count -ne 1) { throw 'Incomplete private trace cleanup.' }
  if (!(Test-Path "$private/events.etl") -or @(Get-ChildItem $path -File).Count -ne 1) { throw 'Incomplete bundle.' }
  $archive = [IO.Compression.ZipFile]::OpenRead("$path/diagnostics.zip")
  try {
    if ((($archive.Entries.FullName | Sort-Object) -join ',') -cne 'report.json,timeline.csv') {
      throw 'Unexpected files in the shareable archive.'
    }
  } finally { $archive.Dispose() }
  Expand-Archive -LiteralPath "$path/diagnostics.zip" -DestinationPath "$path/check"
  $report = Get-Content "$path/check/report.json" -Raw | ConvertFrom-Json
  $rows = @(Import-Csv "$path/check/timeline.csv")
  $marks = @($rows | Where-Object event -eq marker)
  if ($marks.Count -ne 1 -or $report.markers -ne 1) { throw 'Lost or duplicated marker.' }
  $evidence = $report.evidence[0]
  if ($report.evidence.Count -ne 1 -or $rows[$evidence.markerLine - 2].event -ne 'marker') {
    throw 'Missing or misplaced marker evidence.'
  }
  if ($evidence.raw.Count -ne 1 -or $rows[$evidence.raw[0] - 2].event -ne 'toggle.down') {
    throw 'Wrong Raw Input reference.'
  }
  $stuck = $marks[0].details.EndsWith('result=stuck')
  $key = if ($stuck) { 'vk=0xC0 scan=0x29' } else { 'vk=0x19 scan=0x1A' }
  $edges = @($rows | Where-Object { $_.source -eq 'resident' -and $_.event -like 'toggle.*' })
  if ($edges.Count -ne 2 -or $edges[0].event -ne 'toggle.down' -or $edges[1].event -ne 'toggle.up' -or
      !$edges[0].details.EndsWith("$key flags=0x00 model=unknown") -or
      !$edges[1].details.EndsWith("$key flags=0x01 model=unknown")) {
    throw 'Expected exactly one press and matching release despite auto-repeat.'
  }
  if ($stuck) {
    if ($report.tipObserved -or ($rows.source -contains 'mozkey') -or $evidence.keyboard.Count -or $evidence.openChange.Count) {
      throw 'A background TIP event was attributed to the foreground application.'
    }
  } else {
    if ($evidence.keyboard.Count -ne 1 -or $evidence.openChange.Count -ne 1 -or
        $rows[$evidence.keyboard[0] - 2].details -ne 'key=25 hr=0 eaten=1 open=0' -or
        $rows[$evidence.openChange[0] - 2].details -ne 'scheduled=1 open=1') {
      throw 'The target TIP callback or open transition was lost.'
    }
  }
  if ($marks[0].details -notmatch ' provider=(notObserved|unknown) ') {
    throw 'A provider was reported as registered after it was unregistered.'
  }
  $marks[0].details -replace ' provider=(notObserved|unknown)', ''
}
if ('hkl=0x04090409 focus=true hklVsOpposite=unknown result=stuck' -notin $results -or
    'hkl=0x04110411 focus=true hklVsOpposite=changed result=works' -notin $results) {
  throw "Wrong comparison across ETW rotation: $results"
}
Write-Host 'PASS: ETW rotation and exported failure/recovery comparison'

# The final target may live in a transitioned configuration with spaces in its path.
$bin = Join-Path ([IO.Path]::GetTempPath()) ("TIP build " + [guid]::NewGuid())
try {
  $null = New-Item -Type Directory -Path "$bin/win32/tip" -Force
  $dll = Join-Path $bin 'win32/tip/mozc_tip64.dll'
  $events = Join-Path $bin 'events.json'
  $file = @{ name = 'win32/tip/mozc_tip64.dll.dll'; uri = [uri]::new("$dll.dll").AbsoluteUri }
  $event = @{ namedSetOfFiles = @{ files = @($file) } }
  [IO.File]::WriteAllText("$dll.dll", 'intermediate')
  $event | ConvertTo-Json -Depth 5 -Compress | Set-Content $events
  $rejected = $false
  try { & "$PSScriptRoot/Find-Tip.ps1" -Events $events } catch { $rejected = $true }
  if (!$rejected) { throw 'Accepted the intermediate DLL.' }
  [IO.File]::WriteAllText($dll, 'final')
  $file.name = 'win32/tip/mozc_tip64.dll'
  $file.uri = [uri]::new($dll).AbsoluteUri
  $event | ConvertTo-Json -Depth 5 -Compress | Add-Content $events
  $actual = & "$PSScriptRoot/Find-Tip.ps1" -Events $events
  if ($actual -ne [IO.Path]::GetFullPath($dll)) { throw 'Wrong final DLL.' }
} finally {
  Remove-Item -LiteralPath $bin -Force -Recurse
}

# Only the EXE is distributed. Exercise the real collector and ETW helpers
# across separate invocations without registering hotkeys or recording keys.
$folder = Join-Path ([IO.Path]::GetTempPath()) ("診断 CLI " + [guid]::NewGuid())
$null = New-Item -ItemType Directory -Path $folder
$exe = Join-Path $folder 'MozkeyDiagnostics.exe'
Copy-Item ./MozkeyDiagnostics.exe $exe
Push-Location $folder
try {
  # Compare the two real archives without a script, a new session or an extracted report.
  $failure = if ($results[0].EndsWith('result=stuck')) { $created[0] } else { $created[1] }
  $recovery = $created | Where-Object FullName -ne $failure.FullName
  $comparison = & $exe -Action Compare -FailureZip "$($failure.FullName)/diagnostics.zip" -RecoveryZip "$($recovery.FullName)/diagnostics.zip"
  if ($LASTEXITCODE -or "$comparison" -notmatch 'keyboard.*0 → 1' -or "$comparison" -notmatch 'openChange.*0 → 1' -or (Test-Path ./captures)) {
    throw 'Standalone comparison missed the recovery or started a capture.'
  }

  $help = & $exe --help
  if ($LASTEXITCODE -or ("$help" -notmatch 'Launch the diagnostic settings') -or ("$help" -notmatch '--tray')) {
    throw 'The standalone usage does not describe default GUI startup and explicit tray mode.'
  }
  $short = & $exe -h
  if ($LASTEXITCODE -or "$short" -cne "$help") { throw 'Help aliases differ.' }

  # Check the embedded collector so the test covers future options too.
  $package = & $exe --package | ConvertFrom-Json
  $parameters = [scriptblock]::Create($package.Collector).Ast.ParamBlock.Parameters
  foreach ($parameter in $parameters) {
    $name = $parameter.Name.VariablePath.UserPath
    if ("$help" -cnotmatch "-$name\b") { throw "Missing option: -$name" }
    if ($name -eq 'Action') {
      $choices = $parameter.Attributes | Where-Object { $_.TypeName.Name -eq 'ValidateSet' }
      foreach ($choice in $choices.PositionalArguments.Value) {
        if ("$help" -cnotmatch "\b$choice\b") { throw "Missing action: $choice" }
      }
    }
  }

  # Reject invalid invocations before creating a capture or starting the tray.
  $PSNativeCommandUseErrorActionPreference = $false
  $invalid = @(
    @('Unknown'), @('--help','extra'), @('--tray','extra'), @('--gui','extra'), @('--decode'), @('-Unknown'),
    @('-Action','Unknown'), @('-Action','Status','-Minutes'), @('-Minutes','0'), @('-Minutes','241'),
    @('-Action','Diagnose','-DelaySeconds','0'), @('-DelaySeconds','31'), @('-Symptom','Z'),
    @('-Keyboard','USB'), @('-HardwareLayout','UK'), @('-TargetProcess','C:\Program Files\editor.exe'),
    @('-TargetProcess','editor"'), @('-TargetProcess','editor\'),
    @('-Action','Watch','-SnapshotsOnly','-RequireEtw'), @('-Action','WatchImeX','-TipSnapshot'),
    @('-Action','Guided','-FocusSafe'), @('-Action','Record','-NoLock'),
    @('-Action','Snapshot','-Step','bad label'), @('-Action','Mark','-Result','bad'),
    @('-Action','Mark','-ObservedAt','12:00'), @('-Action','Status','-KeepFiles','-Keyboard','Internal')
  )
  foreach ($options in $invalid) {
    & $exe @options 2>$null
    if (!$LASTEXITCODE -or (Test-Path ./captures)) { throw "Accepted invalid arguments: $options" }
  }

  $record = Start-Process -FilePath $exe -ArgumentList '-Action Record -RequireEtw -Minutes 1' -PassThru
  try {
    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    while (!(Test-Path './captures/capture-*/etw-start.txt')) {
      if ($record.HasExited -or [DateTime]::UtcNow -ge $deadline) { throw 'Standalone recording failed.' }
      Start-Sleep -Milliseconds 100
    }
    & $exe -Action Mark -Step smoke-1 -Result Works -ObservedAt 2026-12-19T09:00:00+09:00 -DelaySeconds 0
    if ($LASTEXITCODE) { throw 'Standalone marker failed.' }
    $mark = Get-Content './captures/capture-*/marks-*.json' -Raw | ConvertFrom-Json
    if ($mark.Step -ne 'smoke-1' -or $mark.OperatorResult -ne 'Works' -or
        [DateTimeOffset]$mark.OperationUtc -ne [DateTimeOffset]'2026-12-19T00:00:00Z') {
      throw 'Marker parameters did not survive argument binding.'
    }
    $status = & $exe -Action Status
    if ($LASTEXITCODE -or "$status" -notmatch 'capture-\d{8}-') { throw 'Status lost the active capture.' }
  } finally {
    if (!$record.HasExited) {
      & $exe -Action Stop
      if (!$record.WaitForExit(30000)) { throw 'Recording did not stop.' }
    }
  }
  if ($record.ExitCode) { throw 'Recording returned an error.' }
  $zip = Get-Item './captures/capture-*/diagnostics.zip' -ErrorAction Stop
  if ((Test-Path "$($zip.DirectoryName)/events.etl") -or !(Test-Path "./captures/private/$($zip.Directory.Name)/events.etl")) {
    throw 'Standalone raw trace was not separated.'
  }
  $archive = [IO.Compression.ZipFile]::OpenRead($zip.FullName)
  try {
    if (!$archive.GetEntry('events.csv') -or !$archive.GetEntry('etw-stop.txt') -or $archive.GetEntry('events.etl')) {
      throw 'Standalone export is incomplete or contains raw ETW data.'
    }
  } finally { $archive.Dispose() }
  if (Get-ChildItem . -Recurse -File -Include *.ps1,*.cs,*.dll,*.exe | Where-Object FullName -ne $exe) {
    throw 'Standalone mode left additional program files.'
  }
} finally {
  Pop-Location
  Remove-Item -LiteralPath $folder -Recurse -Force
}
