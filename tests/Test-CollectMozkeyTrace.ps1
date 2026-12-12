[Diagnostics.CodeAnalysis.SuppressMessageAttribute('PSUseDeclaredVarsMoreThanAssignments', '',
  Justification = 'The imported collector functions and fake controller read test fixtures in their caller scope.')]
param([switch] $NativeHotkeys)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# Load the collection functions without dispatching a command or calling Win32.
$collector = Join-Path $PSScriptRoot '../Collect-MozkeyTrace.ps1'
$ast = . (Join-Path $PSScriptRoot 'Import-TestScriptFunctions.ps1') $collector
$lastFunction = $ast.EndBlock.Statements |
  Where-Object { $_ -is [System.Management.Automation.Language.FunctionDefinitionAst] } |
  Select-Object -Last 1
$dispatchSource = $ast.Extent.Text.Substring($lastFunction.Extent.EndOffset - $ast.Extent.StartOffset)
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
  $fakeMozkeyEnableCode = 0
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
  return [pscustomobject]@{ Path = $captureRoot; Manifest = @{ Session = 'fixture' } }
}

function Get-ObservationIndex($Path) {
  $marks = @{}
  foreach ($file in (Get-ChildItem -LiteralPath $Path -Filter 'marks-*.json')) {
    $mark = Get-Content -LiteralPath $file.FullName -Raw | ConvertFrom-Json
    $marks[$mark.Step] = $mark
  }
  return $marks
}

function Initialize-TimedMarkFixture([int] $MozkeyEnableCode = 0) {
  $id = [Guid]::NewGuid().ToString('N')
  $path = Initialize-CaptureFolder 'capture' $id
  Write-JsonFile (Join-Path $path 'capture.json') @{ Session = "Mozkey472-$id" }
  Write-TextFileAtomically $currentFile (Split-Path -Leaf $path)
  [IO.File]::WriteAllLines((Join-Path $path 'etw-start.txt'), @('start_status=0', "mozkey_enable=$MozkeyEnableCode"))
  return $path
}

try {
  Invoke-TestCase 'each interop source compiles independently with Add-Type' {
    foreach ($typeName in @('Mozkey472Snapshot', 'Mozkey472FocusSafeKeys')) {
      Add-Type -LiteralPath (Join-Path $interopSourceRoot "$typeName.cs")
      Assert-True ($null -ne ($typeName -as [type])) "$typeName was not loaded."
    }
  }

  Invoke-TestCase 'GUI thread flags distinguish native menu modes from unrelated state' {
    $gui = [Mozkey472Snapshot+GuiThreadInfo]::new()
    foreach ($flag in @(0x4, 0x8, 0x10)) {
      $gui.Flags = $flag
      Assert-True $gui.IsMenuActive "GUI flag $flag did not report an active menu."
    }
    foreach ($flag in @(0, 0x1, 0x2)) {
      $gui.Flags = $flag
      Assert-True (-not $gui.IsMenuActive) "GUI flag $flag incorrectly reported an active menu."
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
  Invoke-TestCase 'a required Mozkey trace stops before reproduction when ETW is unavailable' {
    function Get-ActiveTime { throw 'Reproduction was offered without the Mozkey trace.' }

    foreach ($scenario in @(@(5, 0, 'start_status=5', 'start'), @(0, 5, 'mozkey_enable=5', 'start,stop'))) {
      $fakeStartCode, $fakeMozkeyEnableCode, $status, $expectedCalls = $scenario
      $fakeControllerCalls.Clear()
      $failure = try { Invoke-Recording -Minutes 1 -RequireEtw 3>$null } catch { $_ }
      Assert-True ($failure.Exception.Message -match 'ETW.*5') 'The ETW failure was not explained.'
      $capture = Get-CurrentCapture
      Assert-True ((Get-Content (Join-Path $capture.Path 'etw-start.txt')) -contains $status) 'The ETW failure details were lost.'
      Assert-True (Test-Path (Join-Path $capture.Path 'complete.txt')) 'The failed capture did not finalize.'
      Assert-True (($fakeControllerCalls -join ',') -eq $expectedCalls) 'The collector handled the ETW session incorrectly.'
    }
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
  Invoke-TestCase 'focus-safe marks preserve TIP snapshot acknowledgement' {
    function Get-ForegroundSnapshot($WaitSeconds, [switch] $TipSnapshot) {
      Assert-True ($WaitSeconds -eq 0 -and $TipSnapshot) 'The TIP query did not run with the foreground sampling.'
      return [ordered]@{
        SnapshotUtc = '2026-12-02T04:45:00.0000000+00:00'
        FocusPresent = $true
        TipSnapshotUtc = '2026-12-02T04:45:00.0200000+00:00'
        TipSnapshotStatus = 'Acknowledged'
      }
    }
    $output = @(Write-CaptureObservation $captureRoot 'unlock-a-stuck' 'SymptomConfirmed' 0 -TipSnapshot 6>&1)
    $file = $output[-1]
    Assert-True (($output -join ' ') -match '診断 DLL が応答' -and
      ($output -join ' ') -notmatch '内部状態を記録しました') 'An ACK alone cannot prove that ETW recorded the event.'
    $mark = Get-Content -LiteralPath $file -Raw | ConvertFrom-Json
    Assert-True ($mark.TipSnapshotStatus -eq 'Acknowledged' -and $mark.TipSnapshotUtc) 'The marker lost the TIP response.'
    Assert-True ($mark.OperatorResult -eq 'SymptomConfirmed') 'The operator result was changed.'
  }

  # Both timed marks can sample the TIP in a single active ETW capture without a hotkey.
  Invoke-TestCase 'timed TIP marks record both sides of the operation without a hotkey' {
    $path = Initialize-TimedMarkFixture
    # Mark runs in a different shell from Record. Its first clock read needs its own Win32 bindings.
    $clock = [pscustomobject]@{ Ticks = [uint64] 0; Ready = $false }
    function Initialize-SnapshotQuery { $clock.Ready = $true }
    function Get-ActiveTime {
      Assert-True $clock.Ready 'Mark read the clock before loading Mozkey472Snapshot.'
      $clock.Ticks += [uint64] [TimeSpan]::FromSeconds(1).Ticks
      return $clock.Ticks
    }
    function Register-CaptureHotkeyListener { throw 'A timed mark must not register hotkeys.' }
    function Get-ForegroundSnapshot($WaitSeconds, [switch] $TipSnapshot) {
      Assert-True ($WaitSeconds -eq 0 -and $TipSnapshot) 'The delayed mark did not request a TIP snapshot.'
      $now = [DateTimeOffset]::UtcNow.ToString('o')
      return [ordered]@{ SnapshotUtc = $now; TipSnapshotUtc = $now; TipSnapshotStatus = 'Acknowledged' }
    }

    [void](& $invokeCollector -Action Mark -TipSnapshot -Step unlock-before -DelaySeconds 1)
    [void](& $invokeCollector -Action Mark -TipSnapshot -Step unlock-after-alt -DelaySeconds 1)
    $marks = Get-ObservationIndex $path
    Assert-True ($marks.Count -eq 2 -and $clock.Ticks -ge [TimeSpan]::FromSeconds(4).Ticks) 'The two delayed marks did not finish waiting.'
    foreach ($step in @('unlock-before', 'unlock-after-alt')) {
      $mark = $marks[$step]
      Assert-True ($mark.TipSnapshotStatus -eq 'Acknowledged' -and $mark.TipSnapshotUtc) 'The mark lost the TIP response.'
      Assert-True ($mark.OperatorResult -eq 'Observed' -and $null -eq $mark.OperationUtc) 'The mark invented an operation result or time.'
    }
    Assert-True ($fakeControllerCalls.Count -eq 0) 'Mark started or stopped the existing ETW session.'
  }

  Invoke-TestCase 'a timed TIP mark requires a successful Mozkey ETW provider' {
    $path = Initialize-TimedMarkFixture -MozkeyEnableCode 5
    function Get-ForegroundSnapshot { throw 'A TIP snapshot is useless without its trace provider.' }

    $failure = $null
    try { & $invokeCollector -Action Mark -TipSnapshot -Step unlock-before -DelaySeconds 0 } catch { $failure = $_ }
    Assert-True ($failure -and $failure.Exception.Message -like '*mozkey_enable=0*') 'Mark did not report the missing Mozkey provider.'
    Assert-True ((Get-ObservationIndex $path).Count -eq 0) 'Mark wrote an observation without the Mozkey provider.'
  }

  Invoke-TestCase 'a timed TIP mark does not sample after its recording ends' {
    $path = Initialize-TimedMarkFixture
    $clock = [pscustomobject]@{ Ticks = [uint64] 0 }
    function Get-ActiveTime {
      [IO.File]::WriteAllText((Join-Path $path 'complete.txt'), 'fixture')
      $clock.Ticks += [uint64] [TimeSpan]::FromSeconds(1).Ticks
      return $clock.Ticks
    }
    function Get-ForegroundSnapshot { throw 'A timed mark must not query a completed recording.' }

    $failure = $null
    try { & $invokeCollector -Action Mark -TipSnapshot -Step unlock-before -DelaySeconds 1 } catch { $failure = $_ }
    Assert-True ($failure -and $failure.Exception.Message -like '*記録が終了*') 'Mark did not report that the recording ended.'
    Assert-True ((Get-ObservationIndex $path).Count -eq 0) 'Mark wrote an observation after the recording ended.'
  }

  # Choosing A shows the switch instruction only after the first TIP response and saves both marks.
  Invoke-TestCase 'the symptom menu starts the timed comparison for a stuck A' {
    $choices = [Collections.Generic.Queue[string]]::new([string[]]@('1','2'))
    function Read-DiagnosisChoice { $choices.Dequeue() }
    $sample = [pscustomobject]@{ Count = 0; Ticks = [uint64]0 }
    function Get-ActiveTime { return $sample.Ticks }
    function Start-Sleep($Milliseconds) { $sample.Ticks += [TimeSpan]::FromMilliseconds($Milliseconds).Ticks }
    function Register-CaptureHotkeyListener { throw 'A timed comparison must not register hotkeys.' }
    function Get-ForegroundSnapshot($WaitSeconds, [switch] $TipSnapshot) {
      Assert-True ($WaitSeconds -eq 0 -and $TipSnapshot) 'The comparison did not request the TIP snapshot.'
      $sample.Count++
      Write-Information "fixture snapshot $($sample.Count)"
      $now = [DateTimeOffset]::UtcNow.ToString('o')
      return [ordered]@{
        SnapshotUtc = $now; TipSnapshotUtc = $now; TipSnapshotStatus = 'Acknowledged'
        ForegroundProcessId = 10; FocusThreadId = 20
        ElapsedSeconds = [TimeSpan]::FromTicks($sample.Ticks).TotalSeconds
      }
    }

    $output = @(& $invokeCollector 3>$null 6>&1)
    $messages = ($output | Where-Object { $_ -is [Management.Automation.InformationRecord] }) -join "`n"
    Assert-True ($choices.Count -eq 0) 'A started ETW without asking which build was available.'
    $first = $messages.IndexOf('fixture snapshot 1')
    $switchAt = $messages.IndexOf('左 Alt+バッククォート')
    Assert-True ($first -ge 0 -and $first -lt $switchAt -and $switchAt -lt $messages.IndexOf('fixture snapshot 2')) 'The switch must be requested between snapshots.'
    $capture = Get-CurrentCapture
    $marks = Get-ObservationIndex $capture.Path
    Assert-True ($marks.Count -eq 2 -and $marks['unlock-before'].ElapsedSeconds -eq 30 -and
      $marks['unlock-after-alt'].ElapsedSeconds -eq 40) 'The two snapshots did not follow the 30 s and 10 s waits.'
    Assert-True (($fakeControllerCalls -join ',') -eq 'start,stop' -and
      (Test-Path -LiteralPath (Join-Path $capture.Path 'complete.txt'))) 'The comparison did not finish ETW.'
  }

  # Even two ACKs cannot establish a comparison if the foreground process or focus thread changed.
  Invoke-TestCase 'timed comparison warns when either target identifier changes and keeps both marks' {
    foreach ($changed in 'ForegroundProcessId', 'FocusThreadId') {
      $sample = [ordered]@{ ForegroundProcessId = 10; FocusThreadId = 20; TipSnapshotStatus = 'Acknowledged' }
      function Get-ForegroundSnapshot {
        $sample[$changed]++
        return $sample
      }
      $output = @(& $invokeCollector -Action Record -RequireEtw -TipSnapshot 3>&1)
      $warnings = ($output | Where-Object { $_ -is [Management.Automation.WarningRecord] }) -join ' '
      Assert-True ($warnings -match '入力先.*比較できません') "No warning for a changed $changed."
      $marks = Get-ObservationIndex (Get-CurrentCapture).Path
      Assert-True ($marks.Count -eq 2 -and
        $marks['unlock-before'].$changed -ne $marks['unlock-after-alt'].$changed) 'The two observations must remain available.'
    }
  }

  # The bundled DLL cannot answer a TIP request. Ordinary A reports must still work without ETW.
  Invoke-TestCase 'the standard A option starts the one-shot watch without ETW or TIP' {
    function Read-DiagnosisChoice { return '1' }
    function Invoke-Recording([switch] $Watch, [switch] $SnapshotsOnly, [int] $Minutes,
        [switch] $WatchImeX, [switch] $RequireEtw, [switch] $TipSnapshot) {
      Assert-True ($Watch -and $SnapshotsOnly -and $Minutes -eq 0) 'Expected an unlimited snapshot-only Watch.'
      Assert-True (-not ($WatchImeX -or $RequireEtw -or $TipSnapshot)) 'The standard watch requested IME X or TIP tracing.'
      return 'watch-started'
    }
    Assert-True ((& $invokeCollector) -eq 'watch-started') 'The A option did not start Watch.'
  }

  Invoke-TestCase 'leaving either menu does not start a recording' {
    function Read-DiagnosisChoice { $choices.Dequeue() }
    function Invoke-Recording { throw 'The menu started a recording after the operator quit.' }

    foreach ($path in 'q', '1q') {
      $choices = [Collections.Generic.Queue[string]]::new([string[]]$path.ToCharArray())
      [void](& $invokeCollector -Action Diagnose)
    }
    Assert-True (-not (Test-Path -LiteralPath $currentFile)) 'The menu published a capture after the operator quit.'
  }

  # The first failed attempt is saved, but the operator is never prompted to change the input state.
  Invoke-TestCase 'a failed first TIP snapshot skips the switch prompt and saves the failure' {
    function Get-ForegroundSnapshot {
      return [ordered]@{ TipSnapshotStatus = 'NotAcknowledged' }
    }

    $output = @(& $invokeCollector -Action Record -RequireEtw -TipSnapshot -DelaySeconds 10 3>&1 6>&1)
    $messages = ($output | Where-Object { $_ -is [Management.Automation.InformationRecord] }) -join "`n"
    $warnings = ($output | Where-Object { $_ -is [Management.Automation.WarningRecord] }) -join "`n"
    Assert-True ($messages -match '10 秒' -and
      $messages -notmatch '2/2|左 Alt\+バッククォート') 'The operator was prompted to switch after a failed first sample.'
    Assert-True ($warnings -match '診断 DLL' -and $warnings -match 'もう一度実行') 'The failure did not tell the operator how to retry.'
    $capture = Get-CurrentCapture
    $marks = Get-ObservationIndex $capture.Path
    Assert-True ($marks.Count -eq 1 -and $marks['unlock-before'].TipSnapshotStatus -eq 'NotAcknowledged') 'The failed before mark was lost or an after mark was added.'
    Assert-True (($fakeControllerCalls -join ',') -eq 'start,stop' -and
      (Test-Path -LiteralPath (Join-Path $capture.Path 'complete.txt'))) 'The comparison did not save the failed run.'
  }

  # A stop between samples must suppress the switch instruction. A failed second sample must retain the first.
  Invoke-TestCase 'interrupted comparisons preserve the before mark and stop ETW' {
    foreach ($stop in $true, $false) {
      $responses = [Collections.Generic.Queue[string]]::new([string[]]@('Acknowledged','SendFailed'))
      function Get-ForegroundSnapshot {
        if ($stop) { [IO.File]::WriteAllText((Join-Path (Get-CurrentCapture).Path 'stop.request'), '') }
        return [ordered]@{ TipSnapshotStatus = $responses.Dequeue(); ForegroundProcessId = 10; FocusThreadId = 20 }
      }
      $fakeControllerCalls.Clear()
      $output = (& $invokeCollector -Action Record -RequireEtw -TipSnapshot 3>&1 6>&1) -join ' '
      $marks = Get-ObservationIndex (Get-CurrentCapture).Path
      Assert-True ($marks['unlock-before'].TipSnapshotStatus -eq 'Acknowledged') 'Lost the first response.'
      Assert-True (($fakeControllerCalls -join ',') -eq 'start,stop') 'ETW was not stopped exactly once.'
      if ($stop) {
        Assert-True ($marks.Count -eq 1 -and $output -notmatch '左 Alt') 'The operator was told to switch after STOP.'
      } else {
        Assert-True ($marks['unlock-after-alt'].TipSnapshotStatus -eq 'SendFailed' -and
          $output -match '操作後.*比較できません') 'The missing second response was not identified.'
      }
    }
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
    Assert-True (-not (Wait-ForegroundSnapshot 101 $request 10)) 'Snapshot wait ignored STOP.'
    $request = Join-Path $captureRoot 'not-requested.stop'
    Assert-True ($null -eq (Read-GuidedKey 'timeout test' @('q') 100 $request)) 'Key wait ignored its deadline.'
    Assert-True (-not (Wait-ForegroundSnapshot 100 $request 10)) 'Snapshot wait ignored its deadline.'
  }

  Invoke-TestCase 'focus-safe keys save operator outcomes and immediately sample the foreground' {
    $started = [DateTimeOffset]::Parse('2026-12-02T04:50:00Z')
    $keys = [pscustomobject]@{
      Queue = [Collections.Generic.Queue[object]]::new()
      Disposed = $false
    }
    foreach ($number in @(8, 9, 10, 11)) {
      $keys.Queue.Enqueue([pscustomobject]@{ Number = $number; ReceivedAt = $started.AddSeconds($number) })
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

    [void](Invoke-Recording -Minutes 120 -FocusSafe -RequireEtw 3>$null)
    Assert-True ($keys.Disposed -and $keys.Queue.Count -eq 0) 'Keys were not processed and released.'
    Assert-True (($fakeControllerCalls -join ',') -eq 'start,stop') 'Focus-safe recording did not finalize ETW.'
    $capture = Get-CurrentCapture
    Assert-True (Test-Path (Join-Path $capture.Path 'complete.txt')) 'Focus-safe recording did not finish.'
    $marks = Get-ObservationIndex $capture.Path
    Assert-True ($marks.Count -eq 3) 'Expected baseline and both separately observed unlock outcomes.'
    Assert-True ($marks['baseline-after'].SnapshotStatus -eq 'Captured') 'Baseline snapshot was missing.'
    $symptom = $marks['unlock-symptom']
    Assert-True ($symptom.OperatorResult -eq 'SymptomConfirmed') 'The symptom was not reported.'
    Assert-True ($symptom.MarkerUtc -eq $started.AddSeconds(9).ToString('o')) 'Hotkey UTC time was not preserved.'
    Assert-True ($null -eq $symptom.OperationUtc) 'The hotkey time was mislabeled as the operation time.'
    Assert-True ($symptom.SnapshotStatus -eq 'Captured' -and $symptom.FocusPresent) 'The foreground metadata was missing.'
    $noSymptom = $marks['unlock-no-symptom']
    Assert-True ($noSymptom.OperatorResult -eq 'SymptomNotObserved') 'The completed negative observation was lost.'
    Assert-True ($noSymptom.SnapshotStatus -eq 'Unavailable') 'Unavailable metadata was not identified.'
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

  $imeWatchScenarios = @(
    @{
      Name = 'IME X watch records repeated observations and finishes only with the stop key'
      Keys = @(8, 9, 8, 11)
      Steps = @('ime-x-absent', 'ime-x-present', 'ime-x-absent')
      Arguments = @{ Action = 'WatchImeX' }
      ControllerCalls = 'start,stop'
    }
    @{
      Name = 'IME X watch keeps a single observed state without inferring the other state'
      Keys = @(9, 11)
      Steps = @('ime-x-present')
      Arguments = @{ Action = 'WatchImeX'; SnapshotsOnly = $true }
      ControllerCalls = ''
    }
    @{
      Name = 'the symptom menu records IME X without ETW or a TIP request'
      Keys = @(9, 8, 11)
      Steps = @('ime-x-present', 'ime-x-absent')
      Arguments = @{ Action = 'Diagnose' }
      ControllerCalls = ''
    }
  )
  foreach ($scenario in $imeWatchScenarios) {
    Invoke-TestCase $scenario.Name {
      $started = [DateTimeOffset]::Parse('2026-12-04T15:05:00Z')
      $keys = [pscustomobject]@{ Queue = [Collections.Generic.Queue[object]]::new(); Disposed = $false }
      for ($index = 0; $index -lt $scenario.Keys.Count; ++$index) {
        $keys.Queue.Enqueue([pscustomobject]@{
          Number = $scenario.Keys[$index]
          ReceivedAt = $started.AddSeconds($index)
        })
      }
      $keys | Add-Member -MemberType ScriptMethod -Name Read -Value { $this.Queue.Dequeue() }
      $keys | Add-Member -MemberType ScriptMethod -Name Dispose -Value { $this.Disposed = $true }
      function Register-CaptureHotkeyListener([int[]] $Numbers) {
        Assert-True (($Numbers -join ',') -eq '8,9,11') 'IME X watch did not register only its observation and stop keys.'
        return $keys
      }
      function Get-ActiveTime { throw 'IME X watch imposed a deadline without a duration.' }
      function Send-FocusSafeAcknowledgement {}
      function Read-DiagnosisChoice { return '2' }
      function Get-ForegroundSnapshot($WaitSeconds, [switch] $TipSnapshot) {
        Assert-True ($WaitSeconds -eq 0 -and -not $TipSnapshot) 'IME X watch delayed sampling or requested TIP state.'
        return [ordered]@{ SnapshotUtc = '2026-12-04T15:05:01.0000000+00:00'; FocusPresent = $true }
      }

      $arguments = $scenario.Arguments
      [void](& $invokeCollector @arguments 3>$null)
      $capture = Get-CurrentCapture
      Assert-True ($keys.Disposed -and $keys.Queue.Count -eq 0) 'IME X watch did not process F11 and release its listener.'
      Assert-True (($fakeControllerCalls -join ',') -eq $scenario.ControllerCalls) 'IME X watch handled ETW incorrectly.'
      Assert-True (Test-Path (Join-Path $capture.Path 'complete.txt')) 'IME X watch did not finish the capture.'
      Assert-True ($null -eq $capture.Manifest.ActiveMinutes) 'IME X watch recorded a duration without -Minutes.'
      $marks = @(Get-ChildItem -LiteralPath $capture.Path -Filter 'marks-*.json' |
        Sort-Object Name | ForEach-Object { Get-Content -LiteralPath $_.FullName -Raw | ConvertFrom-Json })
      Assert-True ($marks.Count -eq $scenario.Steps.Count) 'IME X watch lost or inferred an observation.'
      for ($index = 0; $index -lt $marks.Count; ++$index) {
        $mark = $marks[$index]
        Assert-True ($mark.Step -eq $scenario.Steps[$index] -and $mark.OperatorResult -eq 'Observed') 'The saved state did not match its key.'
        Assert-True ([DateTimeOffset] $mark.MarkerUtc -eq $started.AddSeconds($index)) 'IME X watch lost the hotkey timestamp.'
        Assert-True ($null -eq $mark.OperationUtc -and $null -eq $mark.OperationJst) 'IME X watch invented an operation timestamp.'
        Assert-True ($mark.SnapshotStatus -eq 'Captured' -and $mark.FocusPresent) 'IME X watch lost the foreground state.'
      }
    }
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
        foreach ($numbers in @(@(9, 11), @(8, 9, 11), @())) {
          $listener = if ($numbers.Count) { Register-CaptureHotkeyListener $numbers } else { Register-CaptureHotkeyListener }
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
