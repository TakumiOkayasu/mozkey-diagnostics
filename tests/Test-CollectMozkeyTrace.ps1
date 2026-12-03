Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# Load the collection functions without dispatching a command or calling Win32.
$collector = Join-Path $PSScriptRoot '../Collect-MozkeyTrace.ps1'
$tokens = $null
$parseErrors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile($collector, [ref] $tokens, [ref] $parseErrors)
if ($parseErrors) { throw ($parseErrors | Out-String) }
foreach ($definition in $ast.EndBlock.Statements) {
  if ($definition -is [System.Management.Automation.Language.FunctionDefinitionAst]) {
    . ([scriptblock]::Create($definition.Extent.Text))
  }
}

$root = Join-Path ([IO.Path]::GetTempPath()) ([Guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($root)
$utf8 = [Text.UTF8Encoding]::new($false)
$controller = Join-Path $PSScriptRoot 'fixtures/Fake-MozkeyTraceControl.ps1'
$decoder = Join-Path $root 'decoder.exe'
[IO.File]::WriteAllText($decoder, '')

$fakeControllerCalls = [Collections.Generic.List[string]]::new()
$exported = [Collections.Generic.List[string]]::new()
$failures = [Collections.Generic.List[string]]::new()
$fakeStopCode = 0
$clock = [uint64] 0
function Initialize-NativeQueries {}
function Get-ActiveTime { $script:clock += 600000001; return $script:clock }
function Run-Case($Name, [scriptblock] $Test) {
  $fakeControllerCalls.Clear()
  try {
    & $Test
    Write-Host "PASS $Name"
  } catch {
    $failures.Add($Name)
    Write-Host "FAIL $Name - $($_.Exception.Message)"
  }
}
function Assert-True($Condition, $Message) {
  if (-not $Condition) { throw $Message }
}
function New-Fixture($Name, $StartLog) {
  $path = Join-Path $root $Name
  [void][IO.Directory]::CreateDirectory($path)
  [IO.File]::WriteAllText((Join-Path $path 'etw-starting.txt'), 'fixture')
  [IO.File]::WriteAllText((Join-Path $path 'events.etl'), 'fixture')
  if ($null -ne $StartLog) {
    [IO.File]::WriteAllText((Join-Path $path 'etw-start.txt'), $StartLog)
  }
  return [pscustomobject]@{ Path = $path; Manifest = @{ Session = 'fixture' } }
}

try {
  # Converter failure must preserve the original artifact and withhold CSV.
  Run-Case 'failed decode never publishes a CSV' {
    $fixture = New-Fixture 'decode-failure' $null
    function Start-Process {
      param($FilePath, $ArgumentList, $WindowStyle, $RedirectStandardOutput,
            $RedirectStandardError, [switch] $PassThru, [switch] $Wait)
      [IO.File]::WriteAllText($RedirectStandardOutput, "utc,pid,timestamp")
      [IO.File]::WriteAllText($RedirectStandardError, "failure")
      return [pscustomobject]@{ ExitCode = 1 }
    }
    Export-Trace $fixture.Path 3>$null
    Assert-True (-not (Test-Path (Join-Path $fixture.Path 'events.csv'))) 'A failed decoder published events.csv.'
    Assert-True (Test-Path (Join-Path $fixture.Path 'events.etl')) 'The raw ETL went missing.'
  }
  function Export-Trace($Path) { $exported.Add($Path) }

  Run-Case 'partial provider enable is visible and keeps the recording' {
    $captureRoot = Join-Path $root 'partial-provider'
    [void][IO.Directory]::CreateDirectory($captureRoot)
    $currentFile = Join-Path $captureRoot 'current.txt'
    $SnapshotsOnly = $false
    $Minutes = 1
    $output = @(Start-Recording 3>&1)
    Assert-True (($output -join ' ') -match 'windows_tsf_enable') 'The failed provider was not reported to the operator.'
    $capture = Get-CurrentCapture
    Assert-True ($exported.Contains($capture.Path)) 'The partially armed session was not exported.'
  }
  Run-Case 'truncated start log still stops and exports the trace' {
    $fixture = New-Fixture 'truncated-start' 'mozkey_enable=0'
    Complete-Capture $fixture
    Assert-True ($fakeControllerCalls -contains 'stop') 'No stop was attempted after the incomplete launch.'
    Assert-True ($exported.Contains($fixture.Path)) 'The trace was not exported.'
  }
  Run-Case 'stop with unavailable counters still exports' {
    $fixture = New-Fixture 'stop-more-data' 'start_status=0'
    $fakeStopCode = 234
    Complete-Capture $fixture 3>$null
    Assert-True ($exported.Contains($fixture.Path)) 'STOP ended the session but did not export.'
  }
  Run-Case 'already stopped after interrupted start still exports' {
    $fixture = New-Fixture 'interrupted-start' $null
    $fakeStopCode = 4201
    Complete-Capture $fixture 3>$null
    Assert-True ($exported.Contains($fixture.Path)) 'The existing ETL was not exported.'
  }
  Run-Case 'stop retry preserves the final loss counters' {
    $fixture = New-Fixture 'stop-retry' 'start_status=0'
    $fakeStopCode = 4201
    $stopLog = Join-Path $fixture.Path 'etw-stop.txt'
    [IO.File]::WriteAllLines($stopLog, @('control_status=0', 'events_lost=3', 'log_buffers_lost=2'))
    Complete-Capture $fixture
    Assert-True ((Get-Content $stopLog) -contains 'events_lost=3') 'Retry erased an earlier STOP result.'
  }
  Run-Case 'unconfirmed stop leaves the capture recoverable and exits in error' {
    $fixture = New-Fixture 'stop-denied' 'start_status=0'
    $fakeStopCode = 5
    $failed = $false
    try { Complete-Capture $fixture 3>$null } catch { $failed = $true }
    Assert-True ($failed -and -not (Test-Path (Join-Path $fixture.Path 'complete.txt'))) 'Stop failure was reported as completion.'
    Assert-True (-not $exported.Contains($fixture.Path)) 'Decoded an ETL before recovering STOP.'
  }
  Run-Case 'failed foreground sampling preserves the operation and its UTC time' {
    function Initialize-NativeQueries { throw 'fixture snapshot failure' }
    function Get-ForegroundSnapshot { throw 'fixture snapshot failure' }
    $Action = 'Mark'
    $ObservedAt = '2026-12-02T13:44:30+09:00'
    [void](Write-CaptureObservation $root 'stuck-alt' 'Fails' 0 3>$null)
    $files = @(Get-ChildItem $root -Filter 'marks-*.json')
    Assert-True ($files.Count -eq 1) 'The observation marker was not saved.'
    $file = $files[0]
    $json = Get-Content -LiteralPath $file.FullName -Raw
    $record = $json | ConvertFrom-Json
    Assert-True ($record.OperatorResult -eq 'Fails') 'The operator result was lost.'
    Assert-True ($json -match '"OperationUtc"\s*:\s*"2026-12-02T04:44:30\.0000000\+00:00"') 'The observation offset was not normalized.'
    Assert-True ($null -eq $record.SnapshotUtc -and $record.SnapshotStatus -eq 'Unavailable') 'Sampling failure is not distinguishable.'
  }
  Run-Case 'successful snapshot augments the saved marker' {
    function Get-ForegroundSnapshot {
      return [ordered]@{ SnapshotUtc = '2026-12-02T04:45:00.0000000+00:00'; FocusPresent = $true }
    }
    $Action = 'Snapshot'
    $ObservedAt = ''
    $file = Write-CaptureObservation $root 'standalone' 'Observed' 0
    $record = Get-Content -LiteralPath $file -Raw | ConvertFrom-Json
    Assert-True ($record.SnapshotStatus -eq 'Captured' -and $record.FocusPresent) 'The marker was not updated.'
    Assert-True ($null -eq $record.OperationUtc) 'A missing operation time must stay unknown.'
  }
  Run-Case 'guided mode records all three phases and stops the trace from one invocation' {
    $captureRoot = Join-Path $root 'guided'
    [void][IO.Directory]::CreateDirectory($captureRoot)
    $currentFile = Join-Path $captureRoot 'current.txt'
    $Action = 'Guided'
    $ObservedAt = ''
    $SnapshotsOnly = $false
    $Minutes = 120
    $DelaySeconds = 0
    $fakeStopCode = 0
    $keys = [Collections.Generic.Queue[string]]::new()
    foreach ($key in @('b', 'y', 'y', 'y', 's', 'n', 'u', 'n', 'n', 'y', 'y', 'y', 'q')) {
      $keys.Enqueue($key)
    }
    function Get-ActiveTime { return [uint64] 100 }
    function Read-GuidedKey($Prompt, $Choices, $Deadline, $StopRequest) {
      $answer = $keys.Dequeue()
      Assert-True ($answer -in $Choices) 'The script prompted for an unexpected key.'
      return $answer
    }
    function Get-ForegroundSnapshot {
      if ($keys.Count -eq 9) {
        $baseline = @(Get-ChildItem -LiteralPath (Get-CurrentCapture).Path -Filter 'marks-*baseline-*.json')
        Assert-True ($baseline.Count -eq 4) 'Result markers must be written before the snapshot.'
      }
      return [ordered]@{ FocusPresent = $true }
    }

    [void](Start-Recording -Guided 3>$null)
    Assert-True ($keys.Count -eq 0) 'Not all guided answers were processed.'
    Assert-True (($fakeControllerCalls -join ',') -eq 'start,stop') 'Guided did not start and stop ETW once.'
    $capture = Get-CurrentCapture
    Assert-True (Test-Path (Join-Path $capture.Path 'complete.txt')) 'Guided did not finalize.'
    Assert-True ($exported.Contains($capture.Path)) 'Guided did not export the trace.'

    $marks = @{}
    foreach ($file in (Get-ChildItem -LiteralPath $capture.Path -Filter 'marks-*.json')) {
      $mark = Get-Content -LiteralPath $file.FullName -Raw | ConvertFrom-Json
      $marks[$mark.Step] = $mark
    }
    foreach ($phase in @('baseline', 'stuck', 'notepad')) {
      Assert-True ($marks["$phase-after"].SnapshotStatus -eq 'Captured') "Missing $phase snapshot."
    }
    Assert-True ($marks['baseline-alt'].OperatorResult -eq 'Works') 'Alt success was not recorded.'
    Assert-True ($marks['stuck-alt'].OperatorResult -eq 'Fails') 'Alt failure was not recorded.'
    Assert-True (-not $marks.ContainsKey('stuck-left')) 'Untested click was recorded as an outcome.'
    Assert-True ($marks['stuck-right'].OperatorResult -eq 'NoMenu') 'Missing right-click menu was not recorded.'
    Assert-True ($marks['notepad-right'].OperatorResult -eq 'MenuOpens') 'Notepad menu result was not recorded.'
    Assert-True ($marks['stuck-alt'].SnapshotStatus -eq 'NotRequested') 'Result was mislabeled as a snapshot.'
    Assert-True ($null -eq $marks['stuck-alt'].OperationUtc) 'Guided invented an operation time.'
  }

  Run-Case 'guided key and snapshot waits respect an external stop or timeout' {
    function Get-ActiveTime { return [uint64] 100 }
    $request = Join-Path $root 'guided.stop'
    [IO.File]::WriteAllText($request, '')
    Assert-True ($null -eq (Read-GuidedKey 'stop test' @('q') 101 $request)) 'Key wait ignored STOP.'
    Assert-True (-not (Wait-GuidedSnapshot 101 $request 10)) 'Snapshot wait ignored STOP.'
    $request = Join-Path $root 'not-requested.stop'
    Assert-True ($null -eq (Read-GuidedKey 'timeout test' @('q') 100 $request)) 'Key wait ignored its deadline.'
    Assert-True (-not (Wait-GuidedSnapshot 100 $request 10)) 'Snapshot wait ignored its deadline.'
  }

  if ($failures.Count) { exit 1 }
} finally {
  Remove-Item -LiteralPath $root -Recurse -Force
}
