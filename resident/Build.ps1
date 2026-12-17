param([string] $Tip)
$ErrorActionPreference = 'Stop'
$stage = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($stage)
try {
  $common = @('/nologo','/std:c++23','/utf-8','/EHsc','/we4244','/MT',"/Fo$stage/")
  & cl.exe @common "/Fe$stage/test.exe" resident/test.cpp
  if ($LASTEXITCODE) { throw 'Monitor test build failed.' }
  & "$stage/test.exe"
  if ($LASTEXITCODE) { throw 'Monitor test failed.' }
  $resources = @()
  if ($Tip) {
    Copy-Item -LiteralPath $Tip -Destination "$stage/tip.dll"
    Push-Location $stage
    try {
      '101 RCDATA "tip.dll"' | Set-Content tip.rc -Encoding ascii
      & rc.exe /nologo tip.rc
      if ($LASTEXITCODE) { throw 'TIP resource compilation failed.' }
      $resources = @("$stage/tip.res")
    } finally { Pop-Location }
  }
  & cl.exe @common /DUNICODE /D_UNICODE /DMOZKEY_RESIDENT "/Fe$stage/MozkeyDiagnostics.exe" resident/Tray.cpp Decode-MozkeyTrace.cpp interop/EtwTraceReader.cpp interop/EtwTraceSession.cpp @resources user32.lib shell32.lib ole32.lib uuid.lib advapi32.lib wtsapi32.lib /link /SUBSYSTEM:WINDOWS
  if ($LASTEXITCODE) { throw 'Monitor build failed.' }
  Copy-Item "$stage/MozkeyDiagnostics.exe" . -Force
} finally {
  Remove-Item -LiteralPath $stage -Recurse -Force
}
