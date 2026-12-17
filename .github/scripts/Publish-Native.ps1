$ErrorActionPreference = 'Stop'
$bundle = Join-Path $env:RUNNER_TEMP 'mozkey-diagnostics'
[void][IO.Directory]::CreateDirectory($bundle)
Copy-Item -Path @(
  '*.cpp', '*.hpp', '*.exe', 'Build-NativeHelpers.ps1', 'Build-DiagnosticTip.ps1',
  'Collect-MozkeyTrace.ps1', 'Invoke-Mozkey472Emulation.ps1', 'native-build.json',
  'README.md', 'AGENTS.md', 'LICENSE*', 'Mozkey-v1.4.0-diagnostics.patch'
) -Destination $bundle
Copy-Item -LiteralPath 'interop', 'resident', 'tests', 'diagnostic-tip' -Destination $bundle -Recurse
& (Join-Path $bundle 'Build-NativeHelpers.ps1') -VerifyOnly
