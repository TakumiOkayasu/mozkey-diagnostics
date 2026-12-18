param([string] $Tip)
$ErrorActionPreference = 'Stop'
$stage = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($stage)
try {
  $common = @('/nologo', '/std:c++23', '/utf-8', '/EHsc', '/we4244', '/MT', "/Fo$stage/")
  & cl.exe @common "/Fe$stage/test.exe" resident/test.cpp
  if ($LASTEXITCODE) { throw 'Monitor test build failed.' }
  & "$stage/test.exe"
  if ($LASTEXITCODE) { throw 'Monitor test failed.' }
  # Ship the same script and interop sources used by the standalone script tests.
  $package = @{ Collector = Get-Content -LiteralPath ./Collect-MozkeyTrace.ps1 -Raw }
  foreach ($type in 'Mozkey472Snapshot', 'Mozkey472FocusSafeKeys', 'Mozkey472Toggle') {
    $package[$type] = Get-Content -LiteralPath "./interop/$type.cs" -Raw
  }
  $package | ConvertTo-Json -Compress -EscapeHandling EscapeNonAscii |
    Set-Content -LiteralPath "$stage/collector.json" -Encoding ascii -NoNewline
  Copy-Item -LiteralPath "$PSScriptRoot/Tip.rc", "$PSScriptRoot/Resource.h" -Destination $stage
  $options = @()
  if ($Tip) {
    Copy-Item -LiteralPath $Tip -Destination "$stage/tip.dll"
    $options = @('/d', 'WITH_TIP')
  }
  Push-Location $stage
  try {
    & rc.exe /nologo @options Tip.rc
    if ($LASTEXITCODE) { throw 'Resource compilation failed.' }
  } finally { Pop-Location }
  $sources = @(
    'resident/Tray.cpp'
    'resident/Command.cpp'
    'MozkeyTraceControl.cpp'
    'Decode-MozkeyTrace.cpp'
    'interop/EtwTraceReader.cpp'
    'interop/EtwTraceSession.cpp'
  )
  $libraries = @('user32.lib', 'shell32.lib', 'ole32.lib', 'uuid.lib', 'advapi32.lib', 'wtsapi32.lib')
  $defines = @('/DUNICODE', '/D_UNICODE', '/DMOZKEY_RESIDENT')
  & cl.exe @common @defines "/Fe$stage/MozkeyDiagnostics.exe" @sources "$stage/Tip.res" @libraries /link /SUBSYSTEM:CONSOLE
  if ($LASTEXITCODE) { throw 'Monitor build failed.' }
  Copy-Item "$stage/MozkeyDiagnostics.exe" . -Force
} finally {
  Remove-Item -LiteralPath $stage -Recurse -Force
}
