[Diagnostics.CodeAnalysis.SuppressMessageAttribute('PSUseDeclaredVarsMoreThanAssignments', '',
  Justification = 'The imported collector functions and fake controller read test fixtures in their caller scope.')]
param([switch] $NativeHotkeys)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# Load the collection functions without dispatching a command or calling Win32.
$collector = Join-Path $PSScriptRoot '../Collect-MozkeyTrace.ps1'
$ast = . (Join-Path $PSScriptRoot 'Import-TestScriptFunctions.ps1') $collector
$dispatchSource = $ast.EndBlock.Statements[-1].Extent.Text
$invokeCollector = [scriptblock]::Create("$($ast.ParamBlock.Extent.Text)`n$dispatchSource")
$interopSourceRoot = Join-Path $PSScriptRoot '../interop'

$testRoot = Join-Path ([IO.Path]::GetTempPath()) ([Guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($testRoot)
$utf8 = [Text.UTF8Encoding]::new($false)
$controller = Join-Path $PSScriptRoot 'fixtures/Fake-MozkeyTraceControl.ps1'
$decoder = Join-Path $testRoot 'decoder.exe'
[IO.File]::WriteAllText($decoder, '')

$fakeControllerCalls = [Collections.Generic.List[string]]::new()
$exported = [Collections.Generic.List[string]]::new()
$failures = [Collections.Generic.List[string]]::new()
$clock = [uint64] 0
function Initialize-SnapshotQuery {}
function Get-ActiveTime { $script:clock += 600000001; return $script:clock }
function Invoke-TestCase($Name, [scriptblock] $Test) {
  $captureRoot = Join-Path $testRoot ([Guid]::NewGuid().ToString('N'))
  [void][IO.Directory]::CreateDirectory($captureRoot)
  $currentFile = Join-Path $captureRoot 'current.txt'
  $fakeStopCode = 0
  $fakeStartCode = 0
  $fakeControllerCalls.Clear()
  $exported.Clear()
  try {
    & $Test
    Write-Information -InformationAction Continue "PASS $Name"
  } catch {
    $failures.Add($Name)
    Write-Information -InformationAction Continue "FAIL $Name - $($_.Exception.Message)"
    Write-Information -InformationAction Continue $_.ScriptStackTrace
  }
}
function Assert-True($Condition, $Message) {
  if (-not $Condition) { throw $Message }
}
function Initialize-TraceFixture($StartLog) {
  [IO.File]::WriteAllText((Join-Path $captureRoot 'etw-starting.txt'), 'fixture')
  [IO.File]::WriteAllText((Join-Path $captureRoot 'events.etl'), 'fixture')
  if ($null -ne $StartLog) {
    [IO.File]::WriteAllText((Join-Path $captureRoot 'etw-start.txt'), $StartLog)
  }
  return [pscustomobject]@{
    Path = $captureRoot
    Manifest = @{
      Session = 'fixture'
      RecordingStartUtc = '2026-12-02T04:50:00.0000000+00:00'
      SnapshotsOnlyRequested = $false
      FocusSafeRequested = $false
    }
  }
}

function Get-ObservationIndex($Path) {
  $marks = @{}
  foreach ($file in (Get-ChildItem -LiteralPath $Path -Filter 'marks-*.json')) {
    $mark = Get-Content -LiteralPath $file.FullName -Raw | ConvertFrom-Json
    $marks[$mark.Step] = $mark
  }
  return $marks
}

try {
  Invoke-TestCase 'each interop source compiles independently with Add-Type' {
    foreach ($typeName in @('Mozkey472Snapshot', 'Mozkey472FocusSafeKeys')) {
      Add-Type -LiteralPath (Join-Path $interopSourceRoot "$typeName.cs")
      Assert-True ($null -ne ($typeName -as [type])) "$typeName was not loaded."
    }
  }

  # The production Add-Type calls must retain the same layouts on 32-bit and 64-bit hosts.
  Invoke-TestCase 'the interop buffers retain the Win32 field layout' {
    $index = if ([IntPtr]::Size -eq 8) { 1 } else { 0 }
    $layouts = @(
      @{
        Type = [Mozkey472FocusSafeKeys].GetNestedType('Message', [Reflection.BindingFlags]::NonPublic)
        Size = 32, 48
        Offsets = @{
          Window = 0, 0
          Id = 4, 8
          WParam = 8, 16
          LParam = 12, 24
          Time = 16, 32
          X = 20, 36
          Y = 24, 40
          Private = 28, 44
        }
      }
      @{
        Type = [Mozkey472Snapshot+GuiThreadInfo]
        Size = 48, 72
        Offsets = @{
          Size = 0, 0
          Flags = 4, 4
          Active = 8, 8
          Focus = 12, 16
          Capture = 16, 24
          MenuOwner = 20, 32
          MoveSize = 24, 40
          Caret = 28, 48
          Left = 32, 56
          Top = 36, 60
          Right = 40, 64
          Bottom = 44, 68
        }
      }
    )
    foreach ($layout in $layouts) {
      $type = $layout.Type
      $size = [Runtime.InteropServices.Marshal]::SizeOf([type] $type)
      Assert-True ($size -eq $layout.Size[$index]) "$($type.Name) has unexpected size $size."
      foreach ($field in $layout.Offsets.Keys) {
        $offset = [Runtime.InteropServices.Marshal]::OffsetOf($type, $field).ToInt32()
        Assert-True ($offset -eq $layout.Offsets[$field][$index]) "$($type.Name).$field has unexpected offset $offset."
      }
    }
  }

  # Validate the actual declarations loaded separately by PowerShell.
  Invoke-TestCase 'P/Invoke uses system DLLs and exact Win32 entry points' {
    $flags = [Reflection.BindingFlags] 'Static, Public, NonPublic, DeclaredOnly'
    foreach ($interop in @([Mozkey472Snapshot], [Mozkey472FocusSafeKeys])) {
      $imports = @(foreach ($type in $interop.Assembly.GetTypes()) {
        $type.GetMethods($flags) | Where-Object { $_.Attributes.HasFlag([Reflection.MethodAttributes]::PinvokeImpl) }
      })
      Assert-True ($imports.Count -gt 0) "No P/Invoke declarations were found for $($interop.Name)."
      foreach ($method in $imports) {
        $path = $method.GetCustomAttributes([Runtime.InteropServices.DefaultDllImportSearchPathsAttribute], $false)
        $import = $method.GetCustomAttributes([Runtime.InteropServices.DllImportAttribute], $false)[0]
        $isSystem32 = $path.Count -eq 1 -and $path[0].Paths -eq [Runtime.InteropServices.DllImportSearchPath]::System32
        Assert-True $isSystem32 "$($method.Name) must search System32."
        Assert-True ($import.ExactSpelling) "$($method.Name) must resolve its exact export name."
      }
    }
    $getMessage = [Mozkey472FocusSafeKeys].GetMethod('GetMessageW', $flags)
    Assert-True ($getMessage.ReturnType -eq [int]) 'GetMessageW must preserve the signed error result.'
  }

  # Converter failure must preserve the original artifact and withhold CSV.
  Invoke-TestCase 'failed decode never publishes a CSV' {
    $fixture = Initialize-TraceFixture $null
    function Start-Process {
      [Diagnostics.CodeAnalysis.SuppressMessageAttribute('PSAvoidOverwritingBuiltInCmdlets', '',
        Justification = 'This local mock keeps the failure test from starting the converter.')]
      [Diagnostics.CodeAnalysis.SuppressMessageAttribute('PSUseShouldProcessForStateChangingFunctions', '',
        Justification = 'This local mock writes only the test fixture files.')]
      param($FilePath, $ArgumentList, $WindowStyle, $RedirectStandardOutput,
            $RedirectStandardError, [switch] $PassThru, [switch] $Wait)
      $rawTrace = Join-Path $fixture.Path 'events.etl'
      Assert-True ($FilePath -eq $decoder -and $ArgumentList -eq ('"{0}"' -f $rawTrace)) 'The decoder received an unexpected command line.'
      Assert-True ($WindowStyle -eq 'Hidden' -and $PassThru -and $Wait) 'The decoder must run hidden and finish before publishing CSV.'
      [IO.File]::WriteAllText($RedirectStandardOutput, "utc,pid,timestamp")
      [IO.File]::WriteAllText($RedirectStandardError, "failure")
      return [pscustomobject]@{ ExitCode = 1 }
    }
    Export-Trace $fixture.Path 3>$null
    Assert-True (-not (Test-Path (Join-Path $fixture.Path 'events.csv'))) 'A failed decoder published events.csv.'
    Assert-True (Test-Path (Join-Path $fixture.Path 'events.etl')) 'The raw ETL went missing.'
  }
  # The collector adds JST to the bundled decoder's output, including at midnight.
  Invoke-TestCase 'the exported CSV retains UTC and includes JST' {
    $fixture = Initialize-TraceFixture $null
    function Start-Process {
      param($FilePath, $ArgumentList, $WindowStyle, $RedirectStandardOutput,
            $RedirectStandardError, [switch] $PassThru, [switch] $Wait)

      [IO.File]::WriteAllLines($RedirectStandardOutput, @(
        'utc,pid,tid,source,event_id,event,details'
        '2026-12-04T15:00:00.125Z,12,34,windows-tsf-ui,213,context_menu.requested,"fixture,detail"'
        '2026-12-04T14:59:59.999Z,12,34,mozkey,1,tip.keyboard.down,'
      ))
      return [pscustomobject]@{ ExitCode = 0 }
    }

    $path = Export-Trace $fixture.Path
    $rows = @(Import-Csv -LiteralPath $path)
    Assert-True ($rows.Count -eq 2) 'The exported CSV lost an event.'
    Assert-True ($rows[0].utc -eq '2026-12-04T15:00:00.125Z') 'The original UTC text changed.'
    Assert-True ($rows[0].jst -eq '2026-12-05T00:00:00.1250000+09:00') 'The JST date did not roll over.'
    Assert-True ($rows[0].details -eq 'fixture,detail' -and $rows[1].details -eq '') 'The column contents changed.'
    Assert-True ($rows[1].jst -eq '2026-12-04T23:59:59.9990000+09:00') 'The event order or time changed.'
  }
  # A malformed timestamp must never publish rows that were only partly converted.
  Invoke-TestCase 'invalid decoder output withholds the CSV and retains the ETL' {
    $fixture = Initialize-TraceFixture $null
    function Start-Process {
      param($FilePath, $ArgumentList, $WindowStyle, $RedirectStandardOutput,
            $RedirectStandardError, [switch] $PassThru, [switch] $Wait)

      [IO.File]::WriteAllLines($RedirectStandardOutput, @(
        'utc,pid,tid,source,event_id,event,details'
        '2026-12-04T14:59:59.999Z,12,34,mozkey,1,tip.keyboard.down,'
        'invalid-time,12,34,mozkey,1,tip.keyboard.down,'
      ))
      return [pscustomobject]@{ ExitCode = 0 }
    }

    $failure = $null
    try { Export-Trace $fixture.Path } catch { $failure = $_ }
    Assert-True ($null -ne $failure) 'Invalid conversion was reported as success.'
    Assert-True (-not (Test-Path (Join-Path $fixture.Path 'events.csv'))) 'A partial CSV was published.'
    Assert-True (Test-Path (Join-Path $fixture.Path 'events.etl')) 'The ETL was lost after a conversion error.'
    Assert-True (@(Get-ChildItem $fixture.Path -Filter '*.tmp').Count -eq 0) 'Conversion left temporary files.'
  }
  function Export-Trace($Path) { $exported.Add($Path) }

  Invoke-TestCase 'partial provider enable is visible and keeps the recording' {
    $output = @(Invoke-Recording -Minutes 1 3>&1)
    Assert-True (($output -join ' ') -match 'windows_tsf_enable') 'The failed provider was not reported to the operator.'
    $capture = Get-CurrentCapture
    Assert-True ($exported.Contains($capture.Path)) 'The partially armed session was not exported.'
  }
  Invoke-TestCase 'failed ETW start is distinguishable from a snapshot-only capture' {
    $fakeStartCode = 5
    $path = Invoke-Recording -Minutes 1 3>$null
    $summary = Get-Content -LiteralPath (Join-Path $path 'capture-summary.json') -Raw | ConvertFrom-Json
    Assert-True ($summary.Trace.Status -eq 'StartFailed' -and $summary.Trace.StartStatus -eq 5) 'Access denied looked like a successful trace.'
    Assert-True ($null -eq $summary.Trace.EventsFile) 'Summary advertised events that were not exported.'
    Assert-True (($fakeControllerCalls -join ',') -eq 'start') 'A failed start triggered STOP.'
    Assert-True (Test-Path (Join-Path $path 'complete.txt')) 'Failed ETW start suppressed capture completion.'

    function Get-ActiveTime { throw 'The collector asked for reproduction after ETW failed.' }
    $failure = try { Invoke-Recording -Minutes 1 -RequireEtw 3>$null } catch { $_ }
    Assert-True ($failure.Exception.Message -match 'ETW.*5') 'Required ETW did not stop cleanly on access denied.'
    $capture = Get-CurrentCapture
    Assert-True (Test-Path (Join-Path $capture.Path 'capture-summary.json')) 'Required ETW failure lost its diagnostic result.'
    Assert-True (Test-Path (Join-Path $capture.Path 'complete.txt')) 'Required ETW failure left an unfinished capture.'

    function Get-ActiveTime { $script:clock += 600000001; return $script:clock }
    $path = Invoke-Recording -Minutes 1 -SnapshotsOnly
    $summary = Get-Content -LiteralPath (Join-Path $path 'capture-summary.json') -Raw | ConvertFrom-Json
    Assert-True ($summary.Trace.Status -eq 'NotRequested') 'An intentional snapshot-only capture looked like a failed start.'
  }

  Invoke-TestCase 'truncated start log still stops and exports the trace' {
    $fixture = Initialize-TraceFixture 'mozkey_enable=0'
    Complete-Capture $fixture
    Assert-True ($fakeControllerCalls -contains 'stop') 'No stop was attempted after the incomplete launch.'
    Assert-True ($exported.Contains($fixture.Path)) 'The trace was not exported.'
  }
  Invoke-TestCase 'stop with unavailable counters still exports' {
    $fixture = Initialize-TraceFixture 'start_status=0'
    $fakeStopCode = 234
    Complete-Capture $fixture 3>$null
    Assert-True ($exported.Contains($fixture.Path)) 'STOP ended the session but did not export.'
  }
  Invoke-TestCase 'already stopped after interrupted start still exports' {
    $fixture = Initialize-TraceFixture $null
    $fakeStopCode = 4201
    Complete-Capture $fixture 3>$null
    Assert-True ($exported.Contains($fixture.Path)) 'The existing ETL was not exported.'
  }
  Invoke-TestCase 'stop retry preserves the final loss counters' {
    $fixture = Initialize-TraceFixture 'start_status=0'
    $fakeStopCode = 4201
    $stopLog = Join-Path $fixture.Path 'etw-stop.txt'
    [IO.File]::WriteAllLines($stopLog, @('control_status=0', 'events_lost=3', 'log_buffers_lost=2'))
    Complete-Capture $fixture
    Assert-True ((Get-Content $stopLog) -contains 'events_lost=3') 'Retry erased an earlier STOP result.'
  }
  Invoke-TestCase 'unconfirmed stop leaves the capture recoverable and exits in error' {
    $fixture = Initialize-TraceFixture 'start_status=0'
    $fakeStopCode = 5
    $failed = $false
    try { Complete-Capture $fixture 3>$null } catch { $failed = $true }
    Assert-True ($failed -and -not (Test-Path (Join-Path $fixture.Path 'complete.txt'))) 'Stop failure was reported as completion.'
    Assert-True (-not $exported.Contains($fixture.Path)) 'Decoded an ETL before recovering STOP.'
  }
  Invoke-TestCase 'failed foreground sampling preserves the operation and its UTC time' {
    function Get-ForegroundSnapshot { throw 'fixture snapshot failure' }
    [void](Write-CaptureObservation $captureRoot 'stuck-alt' 'Fails' 0 -ObservedAt '2026-12-02T13:44:30+09:00' 3>$null)
    $files = @(Get-ChildItem $captureRoot -Filter 'marks-*.json')
    Assert-True ($files.Count -eq 1) 'The observation marker was not saved.'
    $file = $files[0]
    $json = Get-Content -LiteralPath $file.FullName -Raw
    $record = $json | ConvertFrom-Json
    Assert-True ($record.OperatorResult -eq 'Fails') 'The operator result was lost.'
    Assert-True ($json -match '"OperationUtc"\s*:\s*"2026-12-02T04:44:30\.0000000\+00:00"') 'The observation offset was not normalized.'
    Assert-True ($json -match '"OperationJst"\s*:\s*"2026-12-02T13:44:30\.0000000\+09:00"') 'The operation time was not written in JST.'
    Assert-True ($null -eq $record.SnapshotUtc -and $record.SnapshotStatus -eq 'Unavailable') 'Sampling failure is not distinguishable.'
  }
  Invoke-TestCase 'successful snapshot augments the saved marker' {
    function Get-ForegroundSnapshot {
      return [ordered]@{ SnapshotUtc = '2026-12-02T04:45:00.0000000+00:00'; FocusPresent = $true }
    }
    $file = Write-CaptureObservation $captureRoot 'standalone' 'Observed' 0 -Standalone
    Assert-True ((Split-Path -Leaf $file) -like 'snapshot-*.json') 'A standalone snapshot used the marker filename.'
    $record = Get-Content -LiteralPath $file -Raw | ConvertFrom-Json
    Assert-True ($record.SnapshotStatus -eq 'Captured' -and $record.FocusPresent) 'The marker was not updated.'
    Assert-True ($null -eq $record.OperationUtc) 'A missing operation time must stay unknown.'
  }
  Invoke-TestCase 'guided mode records all three phases and stops the trace from one invocation' {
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

    [void](Invoke-Recording -Minutes 120 -Guided -SnapshotDelay 0 3>$null)
    Assert-True ($keys.Count -eq 0) 'Not all guided answers were processed.'
    Assert-True (($fakeControllerCalls -join ',') -eq 'start,stop') 'Guided did not start and stop ETW once.'
    $capture = Get-CurrentCapture
    Assert-True (Test-Path (Join-Path $capture.Path 'complete.txt')) 'Guided did not finalize.'
    Assert-True ($exported.Contains($capture.Path)) 'Guided did not export the trace.'

    $marks = Get-ObservationIndex $capture.Path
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

  Invoke-TestCase 'guided key and snapshot waits respect an external stop or timeout' {
    function Get-ActiveTime { return [uint64] 100 }
    $request = Join-Path $captureRoot 'guided.stop'
    [IO.File]::WriteAllText($request, '')
    Assert-True ($null -eq (Read-GuidedKey 'stop test' @('q') 101 $request)) 'Key wait ignored STOP.'
    Assert-True (-not (Wait-GuidedSnapshot 101 $request 10)) 'Snapshot wait ignored STOP.'
    $request = Join-Path $captureRoot 'not-requested.stop'
    Assert-True ($null -eq (Read-GuidedKey 'timeout test' @('q') 100 $request)) 'Key wait ignored its deadline.'
    Assert-True (-not (Wait-GuidedSnapshot 100 $request 10)) 'Snapshot wait ignored its deadline.'
  }

  Invoke-TestCase 'focus-safe keys save operator outcomes and immediately sample the foreground' {
    $started = [DateTimeOffset]::Parse('2026-12-02T04:50:00Z')
    $keys = [pscustomobject]@{
      Queue = [Collections.Generic.Queue[object]]::new()
      Disposed = $false
    }
    $offset = 7
    foreach ($number in @(9, 8, 9, 10, 8, 10, 11)) {
      $keys.Queue.Enqueue([pscustomobject]@{ Number = $number; ReceivedAt = $started.AddSeconds($offset++) })
    }
    $keys | Add-Member -MemberType ScriptMethod -Name Read -Value { $this.Queue.Dequeue() }
    $keys | Add-Member -MemberType ScriptMethod -Name Dispose -Value { $this.Disposed = $true }
    function Register-CaptureHotkeyListener { return $keys }
    function Get-ActiveTime { return [uint64] 100 }
    function Send-FocusSafeAcknowledgement {}
    function Start-Sleep {
      [Diagnostics.CodeAnalysis.SuppressMessageAttribute('PSAvoidOverwritingBuiltInCmdlets', '',
        Justification = 'This local mock fails the test immediately if the recording tries to wait.')]
      [Diagnostics.CodeAnalysis.SuppressMessageAttribute('PSUseShouldProcessForStateChangingFunctions', '',
        Justification = 'This local mock throws without sleeping.')]
      param()

      throw 'An unexpected wait interrupted focus-safe recording.'
    }
    function Get-ForegroundSnapshot($WaitSeconds) {
      Assert-True ($WaitSeconds -eq 0) 'Focus-safe sampling had a delay.'
      $capture = Get-CurrentCapture
      $pending = @(Get-ChildItem -LiteralPath $capture.Path -Filter 'marks-*.json' |
        ForEach-Object { Get-Content -LiteralPath $_.FullName -Raw | ConvertFrom-Json } |
        Where-Object SnapshotStatus -eq 'Pending')
      Assert-True ($pending.Count -eq 1) 'The operator result was not saved before sampling.'
      if ($pending[0].Step -eq 'unlock-no-symptom') { throw 'fake snapshot failure' }
      return [ordered]@{
        SnapshotUtc = '2026-12-02T04:50:11.0000000+00:00'
        FocusPresent = $true
      }
    }

    function Get-WinEvent($FilterHashtable) {
      Assert-True ($FilterHashtable.LogName -eq 'Security' -and ($FilterHashtable.Id -join ',') -eq '4800,4801') 'Unexpected audit events were requested.'
      Assert-True ($FilterHashtable.EndTime -ge $FilterHashtable.StartTime) 'Invalid event query time range.'
      foreach ($values in @(@(4801, 1, 3), @(4801, 2, 2), @(4800, 1, 1))) {
        $event = [pscustomobject]@{
          Id = $values[0]
          TimeCreated = $FilterHashtable.StartTime.AddTicks($values[2])
          TestSession = $values[1]
        }
        $event | Add-Member -MemberType ScriptMethod -Name ToXml -Value {
          return "<Event><EventData><Data Name='TargetUserName'>private-account</Data><Data Name='SessionId'>$($this.TestSession)</Data></EventData></Event>"
        }
        $event | Add-Member -MemberType ScriptMethod -Name Dispose -Value {}
        $event
      }
    }
    function Get-Process($Id) {
      Assert-True ($Id -eq $PID) 'Unexpected process lookup.'
      return [pscustomobject]@{ SessionId = 1 }
    }

    [void](Invoke-Recording -Minutes 120 -FocusSafe 3>$null)
    Assert-True ($keys.Disposed -and $keys.Queue.Count -eq 0) 'Keys were not processed and released.'
    Assert-True (($fakeControllerCalls -join ',') -eq 'start,stop') 'Focus-safe recording did not finalize ETW.'
    $capture = Get-CurrentCapture
    Assert-True (Test-Path (Join-Path $capture.Path 'complete.txt')) 'Focus-safe recording did not finish.'
    $summaryPath = Join-Path $capture.Path 'capture-summary.json'
    $summary = Get-Content -LiteralPath $summaryPath -Raw | ConvertFrom-Json
    $observations = @($summary.Observations)
    $expectedSteps = 'unlock-symptom,baseline-after,unlock-symptom,unlock-no-symptom,baseline-after,unlock-no-symptom'
    Assert-True (($observations.Step -join ',') -eq $expectedSteps) 'Summary omitted or reordered the observations.'
    Assert-True ($null -eq $observations[0].ComparisonAttempt) 'An outcome before F8 was assigned to a later baseline.'
    Assert-True (($observations[1..5].ComparisonAttempt -join ',') -eq '1,1,1,2,2') 'Summary split one comparison or joined two.'
    Assert-True ($observations[1].SnapshotStatus -eq 'Captured') 'Baseline snapshot was missing.'
    $symptom = $observations[2]
    Assert-True ($symptom.OperatorResult -eq 'SymptomConfirmed') 'The symptom was not reported.'
    $summaryJson = Get-Content -LiteralPath $summaryPath -Raw
    Assert-True ($summaryJson -match '"MarkerUtc"\s*:\s*"2026-12-02T04:50:09\.0000000\+00:00"') 'Summary changed the hotkey UTC timestamp.'
    Assert-True ($summaryJson -match '"MarkerJst"\s*:\s*"2026-12-02T13:50:09\.0000000\+09:00"') 'Summary changed the hotkey JST timestamp.'
    Assert-True ($null -eq $symptom.OperationUtc) 'The hotkey time was mislabeled as the operation time.'
    Assert-True ($symptom.SnapshotStatus -eq 'Captured' -and $symptom.FocusPresent) 'The foreground metadata was missing.'
    $noSymptom = $observations[3]
    Assert-True ($noSymptom.OperatorResult -eq 'SymptomNotObserved') 'The completed negative observation was lost.'
    Assert-True ($noSymptom.SnapshotStatus -eq 'Unavailable') 'Unavailable metadata was not identified.'
    Assert-True ($summary.Trace.StartStatus -eq 0 -and $summary.Trace.ProviderStatus.windows_tsf_enable -eq 5) 'Summary hid the partially armed trace.'
    Assert-True ($summary.Trace.StopStatus -eq 0 -and $summary.Trace.EventsLost -eq 3) 'Summary hid event loss.'
    Assert-True ($summary.SessionTransitions.Status -eq 'Observed') 'Summary lost the lock and unlock audit records.'
    Assert-True (($summary.SessionTransitions.Events.Event -join ',') -eq 'Lock,Unlock') 'Summary lost event order or included another session.'
    Assert-True ($summaryJson -notmatch 'private-account') 'Summary included account data.'
  }

  # One F9 press saves the observation before querying the foreground and completes the capture.
  Invoke-TestCase 'watch saves and stops on a single symptom key' {
    $pressed = [DateTimeOffset]::Parse('2026-12-04T15:05:00Z')
    $keys = [pscustomobject]@{ Press = [pscustomobject]@{ Number = 9; ReceivedAt = $pressed }; Disposed = $false }
    $keys | Add-Member -MemberType ScriptMethod -Name Read -Value {
      if ($null -eq $this.Press) { throw 'Watch waited for a second key.' }
      $press = $this.Press
      $this.Press = $null
      return $press
    }
    $keys | Add-Member -MemberType ScriptMethod -Name Dispose -Value { $this.Disposed = $true }
    function Register-CaptureHotkeyListener([int[]] $Numbers) {
      Assert-True (($Numbers -join ',') -eq '9,11') 'Watch registered a key unrelated to saving or stopping.'
      return $keys
    }
    function Get-ActiveTime { throw 'Watch imposed a deadline without a duration.' }
    function Send-FocusSafeAcknowledgement {}
    function Get-ForegroundSnapshot($WaitSeconds) {
      $pending = (Get-ObservationIndex (Get-CurrentCapture).Path)['symptom-observed']
      Assert-True ($WaitSeconds -eq 0 -and $pending.SnapshotStatus -eq 'Pending') 'Watch delayed or lost the first observation.'
      return [ordered]@{ SnapshotUtc = '2026-12-04T15:05:01.0000000+00:00'; FocusPresent = $true }
    }

    [void](& $invokeCollector -Action Watch 3>$null)
    $capture = Get-CurrentCapture
    $marks = Get-ObservationIndex $capture.Path
    $symptom = $marks['symptom-observed']
    Assert-True ($marks.Count -eq 1 -and $symptom.OperatorResult -eq 'Observed') 'Watch inferred a confirmed or negative result.'
    Assert-True ($symptom.MarkerUtc -eq $pressed.ToString('o')) 'Watch lost the hotkey timestamp.'
    Assert-True ($null -eq $symptom.OperationUtc -and $null -eq $symptom.OperationJst) 'Watch invented an operation timestamp.'
    Assert-True ($symptom.SnapshotStatus -eq 'Captured' -and $symptom.FocusPresent) 'Watch lost the foreground state.'
    $json = Get-Content -LiteralPath (Get-ChildItem $capture.Path -Filter 'marks-*.json').FullName -Raw
    Assert-True ($json -match '"MarkerJst"\s*:\s*"2026-12-05T00:05:00\.0000000\+09:00"') 'The hotkey time was not written in JST.'
    Assert-True ($json -match '"SnapshotJst"\s*:\s*"2026-12-05T00:05:01\.0000000\+09:00"') 'The snapshot time was not written in JST.'
    Assert-True ($keys.Disposed -and ($fakeControllerCalls -join ',') -eq 'start,stop') 'Watch did not release the listener or stop ETW.'
    Assert-True (Test-Path (Join-Path $capture.Path 'complete.txt')) 'Watch did not finish the capture.'
  }

  Invoke-TestCase 'watch can stop with no observation' {
    $keys = [pscustomobject]@{ Disposed = $false }
    $keys | Add-Member -MemberType ScriptMethod -Name Read -Value { [pscustomobject]@{ Number = 11 } }
    $keys | Add-Member -MemberType ScriptMethod -Name Dispose -Value { $this.Disposed = $true }
    function Register-CaptureHotkeyListener { return $keys }
    function Get-ActiveTime { throw 'Watch imposed a deadline without a duration.' }
    [void](& $invokeCollector -Action Watch -SnapshotsOnly)
    $capture = Get-CurrentCapture
    Assert-True ($keys.Disposed -and (Test-Path (Join-Path $capture.Path 'complete.txt'))) 'Stopping Watch did not finish.'
    Assert-True ((Get-ObservationIndex $capture.Path).Count -eq 0) 'Stopping Watch produced a symptom outcome.'
  }

  Invoke-TestCase 'a hotkey registration error aborts before opening a recording' {
    function Register-CaptureHotkeyListener { throw 'fake registration failure' }
    $failure = $null
    try { Invoke-Recording -Minutes 1 -FocusSafe } catch { $failure = $_ }
    Assert-True ($failure -and $failure.Exception.Message -eq 'fake registration failure') 'The registration error was hidden.'
    Assert-True ($fakeControllerCalls.Count -eq 0) 'ETW started without hotkeys.'
    Assert-True (-not (Test-Path -LiteralPath $currentFile)) 'A capture was published without hotkeys.'
  }

  Invoke-TestCase 'a focus-safe recording stopped without a result does not record a negative observation' {
    $keys = [pscustomobject]@{ Disposed = $false }
    $keys | Add-Member -MemberType ScriptMethod -Name Read -Value { throw 'The deadline was ignored.' }
    $keys | Add-Member -MemberType ScriptMethod -Name Dispose -Value { $this.Disposed = $true }
    function Register-CaptureHotkeyListener { return $keys }
    [void](Invoke-Recording -Minutes 1 -SnapshotsOnly -FocusSafe 3>$null)
    $capture = Get-CurrentCapture
    Assert-True ($keys.Disposed -and (Test-Path (Join-Path $capture.Path 'complete.txt'))) 'Timeout did not finish.'
    Assert-True (@(Get-ChildItem -LiteralPath $capture.Path -Filter 'marks-*.json').Count -eq 0) 'An outcome was inferred from timeout.'
  }

  if ($NativeHotkeys) {
    Invoke-TestCase 'the Windows interop loads and releases the registered hotkeys' {
      $loaders = @($ast.EndBlock.Statements | Where-Object {
        $_ -is [System.Management.Automation.Language.FunctionDefinitionAst] -and
          $_.Name -in @('Initialize-SnapshotQuery', 'Register-CaptureHotkeyListener')
      } | ForEach-Object { $_.Extent.Text })
      $job = Start-Job -ScriptBlock {
        $ErrorActionPreference = 'Stop'
        $interopRoot = $using:interopSourceRoot
        foreach ($loader in $using:loaders) {
          . ([scriptblock]::Create($loader))
        }
        Initialize-SnapshotQuery
        [uint64] $time = 0
        if (-not [Mozkey472Snapshot]::QueryUnbiasedInterruptTime([ref] $time)) {
          throw 'The native snapshot clock could not be read.'
        }
        # A GUITHREADINFO without cbSize must fail and expose the Win32 error to PowerShell.
        $gui = [Mozkey472Snapshot+GuiThreadInfo]::new()
        $guiRead = [Mozkey472Snapshot]::GetGUIThreadInfo(0, [ref] $gui)
        $guiError = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
        if ($guiRead -or $guiError -eq 0) {
          throw 'The native snapshot query did not report the Win32 error.'
        }
        for ($run = 0; $run -lt 2; ++$run) {
          $listener = if ($run -eq 0) { Register-CaptureHotkeyListener @(9, 11) } else { Register-CaptureHotkeyListener }
          try {
            if ($null -ne $listener.Read()) { throw 'The idle listener did not return null.' }
          } finally {
            $listener.Dispose()
          }
        }
      }
      try {
        Assert-True ($null -ne (Wait-Job $job -Timeout 15)) 'The Windows listener did not exit.'
        Receive-Job $job
        Assert-True ($job.State -eq 'Completed') 'The Windows listener did not release its shortcuts.'
      } finally {
        Remove-Job $job -Force
      }
    }
  }

  if ($failures.Count) { exit 1 }
} finally {
  Remove-Item -LiteralPath $testRoot -Recurse -Force
}
