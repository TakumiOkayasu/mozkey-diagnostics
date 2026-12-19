#Requires -Version 7.0

[CmdletBinding(DefaultParameterSetName = 'Verify')]
param(
  [Parameter(Mandatory)][string] $MozkeyRoot,
  [Parameter(ParameterSetName = 'Verify')][string] $BuildEvents,
  [Parameter(ParameterSetName = 'Package')][switch] $Installer,
  [Parameter(ParameterSetName = 'Package')][switch] $ConfirmQtLicense,
  [Parameter(ParameterSetName = 'Package')][switch] $FocusRecovery
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if ($ConfirmQtLicense -and !$Installer) { throw 'Qt confirmation requires -Installer.' }

function Invoke-DiagnosticCommand([string] $Command, [string[]] $Arguments) {
  # PowerShell 7.0 does not turn a native nonzero exit code into an exception.
  $PSNativeCommandUseErrorActionPreference = $false
  & $Command @Arguments
  if ($LASTEXITCODE -ne 0) { throw "$Command failed (exit $LASTEXITCODE)." }
}

function Build-Installer([string] $OutputPath) {
  Set-Location -LiteralPath 'src'
  Invoke-DiagnosticCommand 'python' @('build_tools/update_deps.py')
  Invoke-DiagnosticCommand 'dotnet' @('tool', 'run', 'wix', '--version')
  Push-Location ..
  try {
    Invoke-DiagnosticCommand 'pwsh' @('-NoProfile', '-File', 'tools/dictionary/prepare_daily_dictionary.ps1')
    Invoke-DiagnosticCommand 'python' @('tools/zenz_runtime/runtime_lock.py', 'check')
  } finally {
    Pop-Location
  }
  $qt = @('build_tools/build_qt.py', '--release', '--target_arch=x64')
  if ($ConfirmQtLicense) { $qt += '--confirm_license' }
  Invoke-DiagnosticCommand 'python' $qt
  Invoke-DiagnosticCommand 'bazelisk' @('build', 'package', '--config=oss_windows', '--config=release_build',
    '--platforms=//:windows-x86_64')
  if (!(Test-Path -LiteralPath $OutputPath -PathType Leaf) -or !(Get-Item -LiteralPath $OutputPath).Length) {
    throw "No installer produced at $OutputPath"
  }
  Write-Host "Diagnostic installer ready for manual installation: $OutputPath"
}

$patch = Join-Path $PSScriptRoot 'Mozkey-v1.4.0-diagnostics.patch'
$environment = @{}
foreach ($name in 'PYTHONUTF8', 'PYTHONIOENCODING', 'ANDROID_NDK_HOME') {
  $environment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
}
$elapsed = [Diagnostics.Stopwatch]::StartNew()
Push-Location -LiteralPath $MozkeyRoot
try {
  $revision = (Invoke-DiagnosticCommand 'git' @('rev-parse', 'HEAD') | Out-String).Trim()
  if ($revision -cne '1e1e7e4d25a30110789b045b2261482610417873') {
    throw 'Expected the pinned Mozkey v1.4.0 checkout.'
  }
  if (Invoke-DiagnosticCommand 'git' @('status', '--porcelain', '--untracked-files=all')) {
    throw 'Use a clean checkout; existing changes and an already applied patch are not overwritten.'
  }
  $patches = @($patch)
  if ($FocusRecovery) {
    if (!$Installer) { throw 'Focus recovery requires -Installer.' }
    $overlay = Join-Path $PSScriptRoot 'Mozkey-545-focus.patch'
    if (!(Test-Path -LiteralPath $overlay -PathType Leaf)) { throw 'Missing Mozkey-545-focus.patch' }
    $patches += $overlay
  }
  $msi = Join-Path $PWD.Path 'src/bazel-bin/win32/installer/Mozc64.msi'
  if ($Installer -and (Test-Path -LiteralPath $msi)) {
    throw 'Mozc64.msi exists. Use a fresh checkout.'
  }
  foreach ($file in $patches) {
    Invoke-DiagnosticCommand 'git' @('apply', '--check', '--', $file)
    Invoke-DiagnosticCommand 'git' @('apply', '--', $file)
  }

  $env:PYTHONUTF8 = '1'
  $env:PYTHONIOENCODING = 'utf-8'
  $env:ANDROID_NDK_HOME = ''
  if ($Installer) {
    Build-Installer $msi
    return
  }
  Set-Location -LiteralPath 'src'
  Invoke-DiagnosticCommand 'python' @('build_tools/update_deps.py', '--noqt', '--noninja', '--nowix', '--nondk')
  # bazel test also builds the DLL; the second target compiles the test changed by the patch.
  # An explicit log directory avoids creating the installed IME's profile during InitMozc.
  $options = @('test', '//win32/tip:mozc_tip64',
    '//win32/tip:tip_input_mode_manager_test', '--config=oss_windows', '--config=release_build',
    '--platforms=//:windows-x86_64', '--build', '--nobuild_tests_only', '--test_output=errors',
    '--cxxopt=-Werror=nullability-completeness', '--host_cxxopt=-Werror=nullability-completeness',
    '--test_arg=--log_dir=.')
  if ($BuildEvents) { $options += "--build_event_json_file=$BuildEvents" }
  Invoke-DiagnosticCommand 'bazelisk' $options
  Write-Host ('Diagnostic TIP verification completed in {0:F1}s.' -f $elapsed.Elapsed.TotalSeconds)
} finally {
  foreach ($name in $environment.Keys) {
    Set-Item -LiteralPath "Env:$name" -Value $environment[$name]
  }
  Pop-Location
}
