#Requires -Version 7.0

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$sourceRoot = Split-Path $PSScriptRoot
$gitExecutable = (Get-Command git -CommandType Application)[0].Source
$root = Join-Path ([IO.Path]::GetTempPath()) ('diagnostic tip tests ' + [Guid]::NewGuid().ToString('N'))
$failures = [Collections.Generic.List[string]]::new()
$expectedRevision = '1e1e7e4d25a30110789b045b2261482610417873'

function Assert-True($Condition, [string] $Message) {
  if (-not $Condition) { throw $Message }
}

function Assert-Rejected([scriptblock] $Action, [string] $Reason) {
  $failure = $null
  try { & $Action } catch { $failure = $_ }
  Assert-True ($null -ne $failure) 'An invalid build was accepted.'
  Assert-True ($failure.Exception.Message.Contains($Reason)) "Wrong failure: $failure"
}

function Invoke-TestCase([string] $Name, [scriptblock] $Test) {
  $fixture = Join-Path $root ([Guid]::NewGuid().ToString('N'))
  $checkout = Join-Path $fixture 'upstream source'
  [void][IO.Directory]::CreateDirectory((Join-Path $checkout 'src'))
  $inputFile = Join-Path $checkout 'src/input.cc'
  [IO.File]::WriteAllText((Join-Path $checkout '.gitattributes'), "* text eol=lf`n")
  [IO.File]::WriteAllText($inputFile, "original`n")
  & $gitExecutable -C $checkout init --quiet
  & $gitExecutable -C $checkout add .
  & $gitExecutable -C $checkout -c user.name=Fixture -c user.email=fixture@example.invalid commit --quiet -m fixture
  if ($LASTEXITCODE -ne 0) { throw 'Unable to create the temporary Git fixture.' }
  $buildScript = Join-Path $fixture 'Build-DiagnosticTip.ps1'
  Copy-Item -LiteralPath (Join-Path $sourceRoot 'Build-DiagnosticTip.ps1') -Destination $buildScript
  $patch = Join-Path $fixture 'Mozkey-v1.4.0-diagnostics.patch'
  [IO.File]::WriteAllText($patch, "diff --git a/src/input.cc b/src/input.cc`n--- a/src/input.cc`n+++ b/src/input.cc`n@@ -1 +1 @@`n-original`n+diagnostic`n")
  $calls = [Collections.Generic.List[object]]::new()
  $state = @{ Revision = $expectedRevision; Fail = ''; Expected = 'diagnostic' }
  $originalLocation = (Get-Location).Path
  $originalEnvironment = @{}
  foreach ($variable in 'PYTHONUTF8', 'PYTHONIOENCODING', 'ANDROID_NDK_HOME') {
    $originalEnvironment[$variable] = [Environment]::GetEnvironmentVariable($variable, 'Process')
  }

  # Only the revision is synthetic; status checks and patch application use real Git.
  function git {
    $calls.Add([pscustomobject]@{ Command = 'git'; Arguments = @($args); Directory = (Get-Location).Path })
    if ($args[0] -eq 'rev-parse') {
      $global:LASTEXITCODE = 0
      return $state.Revision
    }
    & $gitExecutable @args
  }
  function python {
    $calls.Add([pscustomobject]@{ Command = 'python'; Arguments = @($args); Directory = (Get-Location).Path })
    Assert-True ([IO.File]::ReadAllText($inputFile) -ceq "$($state.Expected)`n") 'Dependencies ran before applying the patch.'
    Assert-True ($env:PYTHONUTF8 -ceq '1' -and $env:PYTHONIOENCODING -ceq 'utf-8' -and [string]::IsNullOrEmpty($env:ANDROID_NDK_HOME)) 'The upstream Python/NDK environment was not set.'
    $global:LASTEXITCODE = if ($state.Fail -eq 'dependencies' -or $state.Fail -eq $args[0]) { 23 } else { 0 }
  }
  function dotnet {
    $calls.Add([pscustomobject]@{ Command = 'dotnet'; Arguments = @($args); Directory = (Get-Location).Path })
    $global:LASTEXITCODE = if ($state.Fail -eq 'wix') { 2 } else { 0 }
  }
  function pwsh {
    $calls.Add([pscustomobject]@{ Command = 'pwsh'; Arguments = @($args); Directory = (Get-Location).Path })
    $global:LASTEXITCODE = if ($state.Fail -eq 'dictionary') { 3 } else { 0 }
  }
  $msi = Join-Path $checkout 'src/bazel-bin/win32/installer/Mozc64.msi'
  function bazelisk {
    if ($args[0] -eq 'build' -and !$state.Fail) {
      [void][IO.Directory]::CreateDirectory((Split-Path $msi))
      [IO.File]::WriteAllText($msi, 'new')
    }
    $calls.Add([pscustomobject]@{ Command = 'bazelisk'; Arguments = @($args); Directory = (Get-Location).Path })
    Assert-True ([IO.File]::ReadAllText($inputFile) -ceq "$($state.Expected)`n") 'Bazel received unpatched sources.'
    $global:LASTEXITCODE = if ($state.Fail -eq 'bazel') { 17 } else { 0 }
  }

  try {
    & $Test
    Assert-True ((Get-Location).Path -ceq $originalLocation) 'The caller location was not restored.'
    foreach ($variable in $originalEnvironment.Keys) {
      Assert-True ([Environment]::GetEnvironmentVariable($variable, 'Process') -ceq $originalEnvironment[$variable]) "$variable was not restored."
    }
    Write-Host "PASS $Name"
  } catch {
    $failures.Add($Name)
    Write-Host "FAIL $Name - $($_.Exception.Message)"
  } finally {
    Set-Location -LiteralPath $originalLocation
  }
}

try {
  <#
  Test: apply the diagnostics patch and build the DLL plus the test changed by that patch.
  Expected: real Git changes the source before a single x64 release Bazel invocation; no package build.
  Evidence: inspect the resulting source, tool arguments, and working directories using paths with spaces.
  #>
  Invoke-TestCase 'the patched DLL and regression test share one Bazel invocation' {
    & $buildScript -MozkeyRoot $checkout
    Assert-True ([IO.File]::ReadAllText($inputFile) -ceq "$($state.Expected)`n") 'The patch was only checked, not applied.'
    $dependencies = @($calls | Where-Object Command -eq 'python')
    Assert-True ($dependencies.Count -eq 1) 'Dependency preparation was skipped or repeated.'
    foreach ($argument in 'build_tools/update_deps.py', '--noqt', '--noninja', '--nowix', '--nondk') {
      Assert-True ($argument -in $dependencies[0].Arguments) "Missing dependency option: $argument"
    }
    Assert-True ('--nollvm' -notin $dependencies[0].Arguments -and '--nomsys2' -notin $dependencies[0].Arguments) 'Required toolchains were skipped.'
    $builds = @($calls | Where-Object Command -eq 'bazelisk')
    Assert-True ($builds.Count -eq 1) 'The build was skipped or repeated.'
    $arguments = $builds[0].Arguments
    Assert-True ($arguments[0] -ceq 'test') 'The patched regression test was not run.'
    Assert-True ((@($arguments | Where-Object { $_.StartsWith('//') }) -join ',') -ceq '//win32/tip:mozc_tip64,//win32/tip:tip_input_mode_manager_test') 'The required targets were replaced or expanded.'
    foreach ($argument in '--config=oss_windows', '--config=release_build', '--platforms=//:windows-x86_64', '--build', '--nobuild_tests_only', '--test_arg=--log_dir=.') {
      Assert-True ($argument -in $arguments) "Missing build option: $argument"
    }
    # Shared headers are compiled for both the TIP and build-time tools.
    foreach ($scope in '--cxxopt=', '--host_cxxopt=') {
      $flags = @($arguments | Where-Object { $_.StartsWith($scope) })
      Assert-True ($flags -contains "${scope}-Werror=nullability-completeness") "Missing nullability check for $scope"
    }
    foreach ($call in @($dependencies[0], $builds[0])) {
      Assert-True ($call.Directory -ceq (Join-Path $checkout 'src')) 'The upstream Bazel configuration was not used.'
    }
  }

  # Local builds keep the interactive license prompt. Only an explicit package build can confirm it.
  Invoke-TestCase 'CI may confirm Qt only for an explicitly requested installer' {
    & $buildScript -MozkeyRoot $checkout -Installer -ConfirmQtLicense
    $qt = @($calls | Where-Object { $_.Arguments[0] -eq 'build_tools/build_qt.py' })
    Assert-True ($qt.Count -eq 1 -and '--confirm_license' -in $qt[0].Arguments) 'Missing Qt confirmation.'
  }

  Invoke-TestCase 'a license flag alone cannot start a build' {
    Assert-Rejected { & $buildScript -MozkeyRoot $checkout -ConfirmQtLicense } '-Installer'
    Assert-True ($calls.Count -eq 0) 'Mutated the checkout before validating options.'
  }

  # Compare on identical sources. Recovery must be applied after instrumentation.
  Invoke-TestCase 'optional recovery overlay runs before the package build' {
    $overlay = Join-Path $fixture 'Mozkey-545-focus.patch'
    $change = [IO.File]::ReadAllText($patch).Replace('-original', '-diagnostic').Replace('+diagnostic', '+recovery')
    [IO.File]::WriteAllText($overlay, $change)
    $state.Expected = 'recovery'
    & $buildScript -MozkeyRoot $checkout -Installer -FocusRecovery
    Assert-True ([IO.File]::ReadAllText($inputFile).Trim() -ceq 'recovery') 'Missing input recovery.'
  }
  Invoke-TestCase 'missing recovery overlay stops before dependency preparation' {
    Assert-Rejected { & $buildScript -MozkeyRoot $checkout -Installer -FocusRecovery } 'Mozkey-545-focus.patch'
    Assert-True ('python' -notin $calls.Command) 'Built a mislabeled installer.'
  }

  # Package builds need the full dependency chain. The DLL-only shortcut omits WiX and Qt.
  Invoke-TestCase 'the installer uses the upstream x64 package prerequisites in order' {
    & $buildScript -MozkeyRoot $checkout -Installer
    $steps = @($calls | Where-Object Command -ne 'git')
    Assert-True (($steps.Command -join ',') -eq 'python,dotnet,pwsh,python,python,bazelisk') 'Unexpected packaging steps.'
    Assert-True (($steps[0].Arguments -join ' ') -eq 'build_tools/update_deps.py') 'Skipped installer dependencies.'
    Assert-True (($steps[1].Arguments -join ' ') -eq 'tool run wix --version') 'Missing WiX.'
    Assert-True ($steps[2].Directory -eq $checkout -and $steps[2].Arguments[-1] -eq 'tools/dictionary/prepare_daily_dictionary.ps1') 'Wrong dictionary location.'
    Assert-True ($steps[3].Directory -eq $checkout -and ($steps[3].Arguments -join ' ') -eq 'tools/zenz_runtime/runtime_lock.py check') 'Runtime lock was not checked.'
    Assert-True (($steps[4].Arguments -join ' ') -eq 'build_tools/build_qt.py --release --target_arch=x64') 'Wrong Qt build.'
    Assert-True ($steps[5].Directory -eq (Join-Path $checkout 'src') -and
      ($steps[5].Arguments -join ' ') -eq 'build package --config=oss_windows --config=release_build --platforms=//:windows-x86_64') 'Wrong package configuration.'
    Assert-True (Test-Path -LiteralPath $msi) 'Missing installer.'
  }

  foreach ($mode in 'dependencies','wix','dictionary','tools/zenz_runtime/runtime_lock.py','build_tools/build_qt.py','bazel','missing') {
    Invoke-TestCase "the installer stops on $mode failure" {
      $state.Fail = $mode
      $reason = if ($mode -eq 'missing') { 'Mozc64.msi' } else { 'failed (exit' }
      Assert-Rejected { & $buildScript -MozkeyRoot $checkout -Installer } $reason
      if ($mode -notin 'bazel','missing') {
        Assert-True ('bazelisk' -notin $calls.Command) 'Packaging continued after failure.'
      }
    }
  }

  Invoke-TestCase 'an ignored stale installer prevents patching' {
    Add-Content -LiteralPath (Join-Path $checkout '.git/info/exclude') -Value 'bazel-bin/'
    [void][IO.Directory]::CreateDirectory((Split-Path $msi))
    [IO.File]::WriteAllText($msi, 'old')
    Assert-Rejected { & $buildScript -MozkeyRoot $checkout -Installer } 'Mozc64.msi'
    Assert-True ([IO.File]::ReadAllText($msi) -eq 'old' -and $calls.Count -eq 2) 'Stale package was overwritten.'
  }

  <#
  Test: use a different upstream revision.
  Expected: reject it before modifying source or acquiring dependencies.
  Evidence: the original source and the recorded calls remain unchanged after the revision check.
  #>
  Invoke-TestCase 'a wrong upstream revision stops before mutation' {
    $state.Revision = '0000000000000000000000000000000000000000'
    Assert-Rejected { & $buildScript -MozkeyRoot $checkout } 'v1.4.0'
    Assert-True ($calls.Count -eq 1) 'Work continued after the revision mismatch.'
    Assert-True ([IO.File]::ReadAllText($inputFile) -ceq "original`n") 'Source was changed after rejecting its revision.'
  }

  <#
  Test: pass a checkout containing tracked or untracked local changes.
  Expected: preserve them and refuse to certify a build from unintended inputs.
  Evidence: real git status detects each case before patching or invoking Python/Bazel.
  #>
  Invoke-TestCase 'local changes are preserved and rejected' {
    & $gitExecutable -C $checkout config status.showUntrackedFiles no
    foreach ($mode in 'tracked', 'untracked') {
      if ($mode -eq 'tracked') { [IO.File]::WriteAllText($inputFile, "local change`n") }
      else { [IO.File]::WriteAllText((Join-Path $checkout 'untracked.txt'), 'local change') }
      $calls.Clear()
      Assert-Rejected { & $buildScript -MozkeyRoot $checkout } 'clean checkout'
      Assert-True ($calls.Count -eq 2) 'Work continued after finding local changes.'
      if ($mode -eq 'tracked') {
        Assert-True ([IO.File]::ReadAllText($inputFile) -ceq "local change`n") 'A tracked edit was overwritten.'
        [IO.File]::WriteAllText($inputFile, "original`n")
      } else {
        Assert-True ([IO.File]::ReadAllText((Join-Path $checkout 'untracked.txt')) -ceq 'local change') 'An untracked file was removed.'
      }
    }
  }

  <#
  Test: apply a conflicting diagnostics patch with real Git.
  Expected: fail at git apply --check, retaining the original source and skipping costly tools.
  Evidence: a genuine nonzero native exit code is reported; no apply/Python/Bazel follows it.
  #>
  Invoke-TestCase 'a patch conflict stops before dependency preparation' {
    [IO.File]::WriteAllText($patch, ([IO.File]::ReadAllText($patch).Replace('-original', '-missing')))
    Assert-Rejected { & $buildScript -MozkeyRoot $checkout } 'git failed'
    Assert-True ($calls.Count -eq 3 -and '--check' -in $calls[2].Arguments) 'Work continued after patch validation failed.'
    Assert-True ([IO.File]::ReadAllText($inputFile) -ceq "original`n") 'A failed patch changed source.'
  }

  <#
  Test: dependency preparation or the compile/link/test process returns a nonzero exit code.
  Expected: propagate the failure immediately and restore the caller directory.
  Evidence: dependency failure never reaches Bazel; Bazel failure cannot produce a successful result.
  #>
  foreach ($mode in 'dependencies', 'bazel') {
    Invoke-TestCase "$mode failure fails the build" {
      $state.Fail = $mode
      $reason = if ($mode -eq 'dependencies') { 'python failed (exit 23)' } else { 'bazelisk failed (exit 17)' }
      Assert-Rejected { & $buildScript -MozkeyRoot $checkout } $reason
      $builds = @($calls | Where-Object Command -eq 'bazelisk')
      Assert-True ($builds.Count -eq [int]($mode -eq 'bazel')) 'Commands continued after a failure.'
    }
  }
} finally {
  if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
}

if ($failures.Count) { throw "$($failures.Count) diagnostic TIP build tests failed." }
