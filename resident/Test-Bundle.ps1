$ErrorActionPreference = 'Stop'
$root = Join-Path $env:LOCALAPPDATA 'MozkeyDiagnostics'
$before = @(Get-ChildItem $root -Directory -ErrorAction SilentlyContinue | ForEach-Object FullName)
$process = Start-Process -FilePath ./MozkeyDiagnostics.exe -ArgumentList '--self-test' -Wait -PassThru
if ($process.ExitCode) { throw "ETW rotation failed ($($process.ExitCode))." }
$created = @(Get-ChildItem $root -Directory | Where-Object { $_.FullName -notin $before })
if ($created.Count -ne 2) { throw 'Expected a failure and a recovery capture.' }
$results = foreach ($dir in $created) {
  $path = $dir.FullName
  if (!(Test-Path "$path/events.etl") -or @(Get-ChildItem $path -File).Count -ne 2) { throw 'Incomplete bundle.' }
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
  if ($marks[0].details.EndsWith('result=stuck')) {
    if (!$report.tipObserved -or $evidence.keyboard.Count -or $evidence.openChange.Count) {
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
