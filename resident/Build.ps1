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
  $resources = @()
  if ($Tip) {
    Copy-Item -LiteralPath $Tip -Destination "$stage/tip.dll"
    Copy-Item -LiteralPath "$PSScriptRoot/Tip.rc", "$PSScriptRoot/Resource.h" -Destination $stage
    Push-Location $stage
    try {
      & rc.exe /nologo Tip.rc
      if ($LASTEXITCODE) { throw 'TIP resource compilation failed.' }
      $resources = @("$stage/tip.res")
    } finally { Pop-Location }
  }
  $sources = @(
    'resident/Tray.cpp'
    'Decode-MozkeyTrace.cpp'
    'interop/EtwTraceReader.cpp'
    'interop/EtwTraceSession.cpp'
  )
  $libraries = @('user32.lib', 'shell32.lib', 'ole32.lib', 'uuid.lib', 'advapi32.lib', 'wtsapi32.lib')
  $defines = @('/DUNICODE', '/D_UNICODE', '/DMOZKEY_RESIDENT')
  & cl.exe @common @defines "/Fe$stage/MozkeyDiagnostics.exe" @sources @resources @libraries /link /SUBSYSTEM:WINDOWS
  if ($LASTEXITCODE) { throw 'Monitor build failed.' }
  Copy-Item "$stage/MozkeyDiagnostics.exe" . -Force
} finally {
  Remove-Item -LiteralPath $stage -Recurse -Force
}
