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
  $marks = @(Import-Csv "$path/check/timeline.csv" | Where-Object event -eq marker)
  if ($marks.Count -ne 1 -or $report.markers -ne 1) { throw 'Lost or duplicated marker.' }
  $marks[0].details
}
if ('hkl=0x04090409 focus=true hklVsOpposite=unknown result=stuck' -notin $results -or
    'hkl=0x04110411 focus=true hklVsOpposite=changed result=works' -notin $results) {
  throw "Wrong comparison across ETW rotation: $results"
}
Write-Host 'PASS: ETW rotation and exported failure/recovery comparison'

# The Bazel launcher prints environment settings before the actual output directory.
$bin = Join-Path ([IO.Path]::GetTempPath()) ("TIP build " + [guid]::NewGuid())
try {
  $null = New-Item -Type Directory -Path "$bin/win32/tip" -Force
  $dll = Join-Path $bin 'win32/tip/mozc_tip64.dll'
  $lines = @('BAZEL_LLVM=D:\tools', $bin)
  [IO.File]::WriteAllText("$dll.dll", 'intermediate')
  $rejected = $false
  try { & "$PSScriptRoot/Find-Tip.ps1" -OutputLines $lines } catch { $rejected = $true }
  if (!$rejected) { throw 'Accepted the intermediate DLL.' }
  [IO.File]::WriteAllText($dll, 'final')
  $actual = & "$PSScriptRoot/Find-Tip.ps1" -OutputLines $lines
  if ($actual -ne [IO.Path]::GetFullPath($dll)) { throw 'Wrong final DLL.' }
} finally {
  Remove-Item -LiteralPath $bin -Force -Recurse
}
