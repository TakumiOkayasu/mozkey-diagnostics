$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Initialize-Msvc.ps1"
$events = Join-Path $env:RUNNER_TEMP 'tip-events.json'
$dll = .\resident\Find-Tip.ps1 -Events $events
.\resident\Build.ps1 -Tip $dll
$process = Start-Process -FilePath ./MozkeyDiagnostics.exe -ArgumentList '--export-tip' -Wait -PassThru
$exported = Join-Path $env:LOCALAPPDATA 'MozkeyDiagnostics/mozc_tip64.dll'
if ($process.ExitCode -or (Get-FileHash $exported).Hash -ne (Get-FileHash $dll).Hash) {
  throw 'The embedded TIP differs from the tested build.'
}

# Probe the exported DLL in a short-lived process, without COM registration.
$probe = Join-Path $env:RUNNER_TEMP 'DiagnosticProvider'
& cl.exe /nologo /std:c++23 /EHsc /utf-8 "/Fo$probe.obj" "/Fe$probe.exe" tests/DiagnosticProvider.cpp advapi32.lib
if ($LASTEXITCODE) { throw 'Provider test build failed.' }
& "$probe.exe" $exported
if ($LASTEXITCODE) { throw 'The exported TIP did not register the expected ETW provider.' }
