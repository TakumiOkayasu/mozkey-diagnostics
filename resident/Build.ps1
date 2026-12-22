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
  & cl.exe @common "/Fe$stage/etw-broker-test.exe" tests/EtwBrokerTest.cpp
  if ($LASTEXITCODE) { throw 'ETW broker test build failed.' }
  & "$stage/etw-broker-test.exe"
  if ($LASTEXITCODE) { throw 'ETW broker test failed.' }
  # Ship the same script and interop sources used by the standalone script tests.
  $package = @{ Collector = Get-Content -LiteralPath ./Collect-MozkeyTrace.ps1 -Raw }
  # Pin the NuGet package before reading any assembly. End users only need the EXE.
  $nupkg = Join-Path $stage 'sharpziplib.nupkg'
  Invoke-WebRequest -Uri 'https://api.nuget.org/v3-flatcontainer/sharpziplib/1.4.2/sharpziplib.1.4.2.nupkg' -OutFile $nupkg
  if ((Get-FileHash -LiteralPath $nupkg).Hash -ne 'fe0895aa2930a2b1b65caa9f37db8bca35125ebdf9cc1b99d855f6afc5ff5946') {
    throw 'SharpZipLib package digest mismatch.'
  }
  $dependency = [IO.Compression.ZipFile]::OpenRead($nupkg)
  try {
    $library = $dependency.GetEntry('lib/net6.0/ICSharpCode.SharpZipLib.dll').Open()
    $buffer = [IO.MemoryStream]::new()
    try {
      $library.CopyTo($buffer)
      $package.ArchiveLibrary = [Convert]::ToBase64String($buffer.ToArray())
    } finally { $library.Dispose(); $buffer.Dispose() }
  } finally { $dependency.Dispose() }
  $package.ArchiveLicense = Get-Content -LiteralPath "$PSScriptRoot/SharpZipLib-LICENSE.txt" -Raw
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
    'resident/EtwBroker.cpp'
    'resident/DiagnosticsDialog.cpp'
    'resident/GuiWorker.cpp'
    'MozkeyTraceControl.cpp'
    'Decode-MozkeyTrace.cpp'
    'interop/EtwTraceReader.cpp'
    'interop/EtwTraceSession.cpp'
  )
  $libraries = @('user32.lib', 'shell32.lib', 'ole32.lib', 'uuid.lib', 'advapi32.lib', 'wtsapi32.lib')
  $defines = @('/DUNICODE', '/D_UNICODE', '/DMOZKEY_RESIDENT')
  & cl.exe @common @defines "/Fe$stage/MozkeyDiagnostics.exe" @sources "$stage/Tip.res" @libraries /link /SUBSYSTEM:CONSOLE /DEPENDENTLOADFLAG:0x800
  if ($LASTEXITCODE) { throw 'Monitor build failed.' }
  Copy-Item "$stage/MozkeyDiagnostics.exe" . -Force
} finally {
  Remove-Item -LiteralPath $stage -Recurse -Force
}
