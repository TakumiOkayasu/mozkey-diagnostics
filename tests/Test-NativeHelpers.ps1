#Requires -Version 7.0

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$sourceRoot = Split-Path $PSScriptRoot
. (Join-Path $PSScriptRoot 'fixtures/NativeBuildFixture.ps1')
[void](. (Join-Path $PSScriptRoot 'Import-TestScriptFunctions.ps1') (Join-Path $sourceRoot 'Build-NativeHelpers.ps1'))
[void](. (Join-Path $PSScriptRoot 'Import-TestScriptFunctions.ps1') (Join-Path $sourceRoot 'Collect-MozkeyTrace.ps1'))

$root = Join-Path ([IO.Path]::GetTempPath()) ("native tests " + [Guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($root)
$failures = [Collections.Generic.List[string]]::new()
$utf8 = [Text.UTF8Encoding]::new($false)

function Assert-True($Condition, [string] $Message) {
  if (-not $Condition) { throw $Message }
}

function Assert-Rejected([scriptblock] $Action, [string] $Reason) {
  $errorRecord = $null
  try { & $Action } catch { $errorRecord = $_ }
  Assert-True ($null -ne $errorRecord) 'An invalid build was accepted.'
  Assert-True ($errorRecord.Exception.Message -match [regex]::Escape($Reason)) "Wrong failure: $errorRecord"
}

function Invoke-TestCase([string] $Name, [scriptblock] $Test) {
  $bundle = Join-Path $root ([Guid]::NewGuid().ToString('N'))
  Copy-NativeBuildFixture $sourceRoot $bundle
  $nativeBuildScript = Join-Path $bundle 'Build-NativeHelpers.ps1'
  $decoder = Join-Path $bundle 'Decode-MozkeyTrace.exe'
  $controller = Join-Path $PSScriptRoot 'fixtures/Fake-MozkeyTraceControl.ps1'
  $fakeControllerCalls = [Collections.Generic.List[string]]::new()
  $fakeStartCode = 0
  $fakeStopCode = 0
  $fakeMozkeyEnableCode = 0
  try {
    & $Test
    Write-Host "PASS $Name"
  } catch {
    $failures.Add($Name)
    Write-Host "FAIL $Name - $($_.Exception.Message)"
    Write-Host $_.ScriptStackTrace
  }
}

try {
  <#
  Test: refuse an old decoder before starting ETW.
  Expected: no controller call and no start marker after a source change.
  Evidence: the real collector and verifier run against a changed fixture source.
  #>
  Invoke-TestCase 'stale native sources prevent ETW start' {
    Add-Content -LiteralPath (Join-Path $bundle 'Decode-MozkeyTrace.cpp') -Value '// changed'
    $capture = [pscustomobject]@{ Path = $bundle; Manifest = @{ Session = 'fixture' } }
    Assert-Rejected { Open-EtwSession $capture } '再ビルド'
    Assert-True ($fakeControllerCalls.Count -eq 0) 'An unverified controller was started.'
    Assert-True (-not (Test-Path (Join-Path $bundle 'etw-starting.txt'))) 'An ETW start was published before verification.'
  }

  <#
  Test: preserve ETL when the decoder was replaced after a capture began.
  Expected: no decoder process or CSV, and unchanged raw evidence.
  Evidence: intercept only process creation; use the actual file verification.
  #>
  Invoke-TestCase 'a replaced decoder cannot publish a CSV' {
    [IO.File]::WriteAllText((Join-Path $bundle 'events.etl'), 'raw fixture')
    [IO.File]::WriteAllText($decoder, 'replaced decoder')
    $calls = [Collections.Generic.List[string]]::new()
    function Start-Process {
      param($FilePath, $ArgumentList, $WindowStyle, $RedirectStandardOutput,
        $RedirectStandardError, [switch] $PassThru, [switch] $Wait)
      $calls.Add($FilePath)
      [IO.File]::WriteAllText($RedirectStandardOutput, "utc,event`n2026-12-14T00:00:00.000Z,fixture`n")
      return [pscustomobject]@{ ExitCode = 0 }
    }
    Assert-Rejected { Export-Trace $bundle } '再ビルド'
    Assert-True ($calls.Count -eq 0) 'An unverified decoder ran.'
    Assert-True (-not (Test-Path (Join-Path $bundle 'events.csv'))) 'Unverified output was published.'
    Assert-True ([IO.File]::ReadAllText((Join-Path $bundle 'events.etl')) -ceq 'raw fixture') 'The ETL changed.'
  }

  <#
  Test: stop legacy or already-running captures after source changes.
  Expected: Stop remains available even when no build manifest exists.
  Evidence: observe the fake controller command and the saved stop result.
  #>
  Invoke-TestCase 'legacy ETW cleanup does not require a source manifest' {
    Remove-Item -LiteralPath (Join-Path $bundle 'native-build.json')
    $capture = [pscustomobject]@{ Path = $bundle; Manifest = @{ Session = 'fixture' } }
    Close-EtwSession $capture
    Assert-True ($fakeControllerCalls.Count -eq 1 -and $fakeControllerCalls[0] -eq 'stop') 'ETW was not stopped.'
    Assert-True ((Get-Content (Join-Path $bundle 'etw-stop.txt')) -contains 'control_status=0') 'The stop result was lost.'
  }

  <#
  Test: check the real isolated-emulation entrypoint before it loads a DLL.
  Expected: exit 2 with a rebuild reason and no native-case output files.
  Evidence: launch the script with a replaced fake EXE and a synthetic DLL file.
  #>
  Invoke-TestCase 'isolated emulation refuses a replaced executable before loading a DLL' {
    $scriptPath = Join-Path $bundle 'Invoke-Mozkey472Emulation.ps1'
    Copy-Item -LiteralPath (Join-Path $sourceRoot 'Invoke-Mozkey472Emulation.ps1') -Destination $scriptPath
    $tip = Join-Path $bundle 'fixture.dll'
    [IO.File]::WriteAllText($tip, 'synthetic DLL, never loaded')
    [IO.File]::WriteAllText((Join-Path $bundle 'Mozkey472Emulation.exe'), 'replaced executable')
    $pwsh = (Get-Process -Id $PID).Path
    $output = & $pwsh -NoProfile -File $scriptPath -TipDll $tip 2>&1
    Assert-True ($LASTEXITCODE -eq 2) "Emulation did not reject the invalid bundle: $output"
    $summaries = @(Get-ChildItem -LiteralPath (Join-Path $bundle 'captures') -Recurse -Filter 'summary.txt')
    Assert-True ($summaries.Count -eq 1) 'The emulation failure reason was not saved.'
    Assert-True ([IO.File]::ReadAllText($summaries[0].FullName).Contains('再ビルド')) 'The entrypoint reached process creation instead of rejecting the build.'
    Assert-True (@(Get-ChildItem -LiteralPath $bundle -Recurse -Filter '*.stdout.txt').Count -eq 0) 'An unverified emulation case was run.'
  }

  <#
  Test: allow status inspection without any native executable or manifest.
  Expected: status succeeds and does not attempt to build or execute native code.
  Evidence: run the actual collector from an otherwise empty temporary directory.
  #>
  Invoke-TestCase 'status remains available without native tools' {
    $statusRoot = Join-Path $bundle 'status only'
    [void][IO.Directory]::CreateDirectory($statusRoot)
    $scriptPath = Join-Path $statusRoot 'Collect-MozkeyTrace.ps1'
    Copy-Item -LiteralPath (Join-Path $sourceRoot 'Collect-MozkeyTrace.ps1') -Destination $scriptPath
    $pwsh = (Get-Process -Id $PID).Path
    $output = & $pwsh -NoProfile -File $scriptPath -Action Status
    Assert-True ($LASTEXITCODE -eq 0 -and $output -contains '記録はまだ始まっていません。') 'Status required an unused executable.'
  }

  <#
  Test: accept a complete, independently stamped bundle after relocation.
  Expected: verification is read-only and does not require a compiler or Git.
  Evidence: source and binary bytes match the independently constructed manifest.
  #>
  Invoke-TestCase 'matching files verify from a path with spaces without a compiler' {
    $manifest = Join-Path $bundle 'native-build.json'
    $before = [IO.File]::ReadAllBytes($manifest)
    & $nativeBuildScript -VerifyOnly
    Assert-True ([Convert]::ToBase64String($before) -ceq [Convert]::ToBase64String([IO.File]::ReadAllBytes($manifest))) 'Verification rewrote the manifest.'
  }

  <#
  Test: compare content, not file size or timestamps, for every native input.
  Expected: changes to C++ files, headers, the build script, or EXEs are rejected.
  Evidence: keep the length and LastWriteTimeUtc unchanged for each mutation.
  #>
  Invoke-TestCase 'all native inputs and outputs are checked by content' {
    $files = @(Get-ChildItem -LiteralPath $bundle -Recurse -File |
      Where-Object { $_.Extension -in '.cpp', '.hpp', '.exe' -or $_.Name -eq 'Build-NativeHelpers.ps1' })
    # Change a comment in the build script without changing the verifier's behavior.
    foreach ($file in $files | Where-Object Name -ne 'Build-NativeHelpers.ps1') {
      $original = [IO.File]::ReadAllBytes($file.FullName)
      $changed = [byte[]]$original.Clone()
      $changed[0] = $changed[0] -bxor 1
      $time = $file.LastWriteTimeUtc
      try {
        [IO.File]::WriteAllBytes($file.FullName, $changed)
        [IO.File]::SetLastWriteTimeUtc($file.FullName, $time)
        Assert-Rejected { & $nativeBuildScript -VerifyOnly } '再ビルド'
      } finally { [IO.File]::WriteAllBytes($file.FullName, $original) }
    }
    Add-Content -LiteralPath $nativeBuildScript -Value '# changed build instructions'
    Assert-Rejected { & $nativeBuildScript -VerifyOnly } '再ビルド'
  }

  <#
  Test: include additions and deletions in the native input set.
  Expected: a new header or a missing input requires a new build.
  Evidence: an otherwise matching fixture is rejected in both cases.
  #>
  Invoke-TestCase 'added or missing native inputs require a rebuild' {
    $extra = Join-Path $bundle 'interop/Extra.hpp'
    [IO.File]::WriteAllText($extra, '// new input')
    Assert-Rejected { & $nativeBuildScript -VerifyOnly } '再ビルド'
    Remove-Item -LiteralPath $extra
    [void][IO.Directory]::CreateDirectory((Join-Path $bundle 'interop/include'))
    $nested = Join-Path $bundle 'interop/include/Extra.hpp'
    [IO.File]::WriteAllText($nested, '// new nested include')
    Assert-Rejected { & $nativeBuildScript -VerifyOnly } '再ビルド'
    Remove-Item -LiteralPath $nested
    Remove-Item -LiteralPath (Join-Path $bundle 'PrintLine.hpp')
    Assert-Rejected { & $nativeBuildScript -VerifyOnly } '再ビルド'
  }

  <#
  Test: fail closed on missing, malformed, incomplete, or unknown build records.
  Expected: no invalid record authorizes execution; non-native docs do not invalidate a build.
  Evidence: change the record independently of the production writer.
  #>
  Invoke-TestCase 'invalid build records are rejected and documentation is not a build input' {
    $path = Join-Path $bundle 'native-build.json'
    $valid = Get-Content -LiteralPath $path -Raw
    foreach ($bad in @('', '{', '{"SchemaVersion":99}', '{"SchemaVersion":1,"Sources":{},"Binaries":{}}')) {
      [IO.File]::WriteAllText($path, $bad)
      Assert-Rejected { & $nativeBuildScript -VerifyOnly } '再ビルド'
    }
    $record = $valid | ConvertFrom-Json -AsHashtable
    $record.SchemaVersion = @()
    $record | ConvertTo-Json -Depth 3 | Set-Content -LiteralPath $path
    Assert-Rejected { & $nativeBuildScript -VerifyOnly } '再ビルド'
    [IO.File]::WriteAllText($path, $valid)
    $record = $valid | ConvertFrom-Json -AsHashtable
    $record.Binaries.Remove('MozkeyTraceControl.exe')
    $record | ConvertTo-Json -Depth 3 | Set-Content -LiteralPath $path
    Assert-Rejected { & $nativeBuildScript -VerifyOnly -Name Decode-MozkeyTrace } '再ビルド'
    Remove-Item -LiteralPath $path
    Assert-Rejected { & $nativeBuildScript -VerifyOnly } '再ビルド'
    [IO.File]::WriteAllText($path, $valid)
    [IO.File]::WriteAllText((Join-Path $bundle 'README.md'), 'documentation only')
    & $nativeBuildScript -VerifyOnly
  }

  <#
  Test: prevent an empty requested-name array from skipping executable verification.
  Expected: the public verifier rejects the empty selection.
  Evidence: a replaced EXE must not pass by supplying -Name @().
  #>
  Invoke-TestCase 'an empty tool selection cannot skip executable verification' {
    [IO.File]::WriteAllText($decoder, 'replaced decoder')
    Assert-Rejected { & $nativeBuildScript -VerifyOnly -Name @() } 'Name'
  }

  <#
  Test: reject a JSON array where a source digest must be a scalar string.
  Expected: a malformed record cannot hide an actual source change.
  Evidence: replace just one digest with [] and independently modify that source.
  #>
  Invoke-TestCase 'a non-string source hash cannot conceal changed source' {
    $path = Join-Path $bundle 'native-build.json'
    $record = Get-Content -LiteralPath $path -Raw | ConvertFrom-Json -AsHashtable
    $record.Sources['Decode-MozkeyTrace.cpp'] = @()
    $record | ConvertTo-Json -Depth 3 | Set-Content -LiteralPath $path
    Add-Content -LiteralPath (Join-Path $bundle 'Decode-MozkeyTrace.cpp') -Value '// modified source'
    Assert-Rejected { & $nativeBuildScript -VerifyOnly } '再ビルド'
  }

  <#
  Test: build and self-test the staged executables before publishing any output.
  Expected: all three EXEs and their source/output hashes are published together after success.
  Evidence: replace only the compiler/process boundary, inspect the actual files and verifier.
  #>
  Invoke-TestCase 'a successful build publishes only self-tested staged outputs' {
    $oldDecoder = [IO.File]::ReadAllText($decoder)
    $state = @{ Compiles = 0; SelfTest = $false }
    function Invoke-NativeBuildCommand([string] $Command, [string[]] $Arguments) {
      Assert-True ([IO.File]::ReadAllText($decoder) -ceq $oldDecoder) 'An output was published before all checks finished.'
      if ($Command -eq 'cl.exe') {
        ++$state.Compiles
        $output = @($Arguments | Where-Object { $_.StartsWith('/Fe') })
        Assert-True ($output.Count -eq 1) 'The compiler has no unique output path.'
        $path = $output[0].Substring(3)
        Assert-True ((Split-Path $path) -ne $bundle) 'The compiler can overwrite a published EXE.'
        [IO.File]::WriteAllText($path, ('built ' + [IO.Path]::GetFileName($path)))
      } else {
        Assert-True ($state.Compiles -eq 3 -and ($Arguments -join ',') -eq '--self-test') 'The decoder self-test was not called after building all tools.'
        Assert-True ((Split-Path $Command) -ne $bundle) 'The old decoder was self-tested.'
        $state.SelfTest = $true
      }
    }
    Invoke-NativeBuild $bundle
    Assert-True $state.SelfTest 'No decoder self-test ran.'
    & $nativeBuildScript -VerifyOnly
    foreach ($name in 'Decode-MozkeyTrace', 'MozkeyTraceControl', 'Mozkey472Emulation') {
      Assert-True ([IO.File]::ReadAllText((Join-Path $bundle "$name.exe")) -ceq "built $name.exe") "$name was not published."
    }
    Assert-True (@(Get-ChildItem -LiteralPath $bundle -Directory -Force -Filter '.native-build-*').Count -eq 0) 'The build stage was not removed.'
  }

  <#
  Test: reject failed compiles, missing outputs, failed self-tests, and source edits during a build.
  Expected: preserve the old EXEs and record; never certify old binaries with new source hashes.
  Evidence: independently hash the published files before and after each failed build.
  #>
  Invoke-TestCase 'a failed build never publishes or restamps existing outputs' {
    $source = Join-Path $bundle 'Decode-MozkeyTrace.cpp'
    $originalSource = [IO.File]::ReadAllBytes($source)
    $published = @('Decode-MozkeyTrace.exe', 'MozkeyTraceControl.exe', 'Mozkey472Emulation.exe', 'native-build.json')
    $originalHashes = @{}
    foreach ($file in $published) { $originalHashes[$file] = (Get-FileHash (Join-Path $bundle $file)).Hash }
    foreach ($mode in 'compile-error', 'missing-output', 'self-test-error', 'source-changed') {
      $state = @{ Compiles = 0 }
      function Invoke-NativeBuildCommand([string] $Command, [string[]] $Arguments) {
        if ($Command -eq 'cl.exe') {
          ++$state.Compiles
          if ($mode -eq 'compile-error' -and $state.Compiles -eq 2) { throw 'fixture compiler failure' }
          if ($mode -eq 'missing-output' -and $state.Compiles -eq 2) { return }
          $output = @($Arguments | Where-Object { $_.StartsWith('/Fe') })[0].Substring(3)
          [IO.File]::WriteAllText($output, 'new fixture output')
        } else {
          if ($mode -eq 'self-test-error') { throw 'fixture decoder failure' }
          if ($mode -eq 'source-changed') { Add-Content -LiteralPath $source -Value '// changed during build' }
        }
      }
      $errorRecord = $null
      try { Invoke-NativeBuild $bundle } catch { $errorRecord = $_ }
      Assert-True ($null -ne $errorRecord) "Build accepted $mode."
      foreach ($file in $published) {
        Assert-True ((Get-FileHash (Join-Path $bundle $file)).Hash -ceq $originalHashes[$file]) "$mode replaced $file."
      }
      if ($mode -eq 'source-changed') {
        Assert-Rejected { & $nativeBuildScript -VerifyOnly } '再ビルド'
      }
      Assert-True (@(Get-ChildItem -LiteralPath $bundle -Directory -Force -Filter '.native-build-*').Count -eq 0) "$mode left a staging directory."
      [IO.File]::WriteAllBytes($source, $originalSource)
    }
    & $nativeBuildScript -VerifyOnly
  }

  <#
  Test: handle nonzero native exit codes even under the PowerShell 7.0 default behavior.
  Expected: a failed external process terminates the build; zero succeeds.
  Evidence: run a real, isolated PowerShell process with explicit exit codes.
  #>
  Invoke-TestCase 'native command exit codes determine build success' {
    $pwsh = (Get-Process -Id $PID).Path
    Invoke-NativeBuildCommand $pwsh @('-NoProfile', '-Command', 'exit 0')
    Assert-Rejected { Invoke-NativeBuildCommand $pwsh @('-NoProfile', '-Command', 'exit 23') } '23'
  }
} finally {
  Remove-Item -LiteralPath $root -Recurse -Force
}

if ($failures.Count) { throw "$($failures.Count) native build tests failed." }
