[Diagnostics.CodeAnalysis.SuppressMessageAttribute('PSUseDeclaredVarsMoreThanAssignments', '',
  Justification = 'The imported collector functions and fake controller read test fixtures in their caller scope.')]
param([switch] $NativeHotkeys, [switch] $NativeTip)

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
. (Join-Path $PSScriptRoot 'fixtures/NativeBuildFixture.ps1')
Copy-NativeBuildFixture (Split-Path $PSScriptRoot) $testRoot
$nativeBuildScript = Join-Path $testRoot 'Build-NativeHelpers.ps1'
$utf8 = [Text.UTF8Encoding]::new($false)
$controller = Join-Path $PSScriptRoot 'fixtures/Fake-MozkeyTraceControl.ps1'
$decoder = Join-Path $testRoot 'Decode-MozkeyTrace.exe'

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
  $fakeStopOutput = $null
  $fakeStartCode = 0
  $fakeStartOutput = $null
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

function New-InputState([int] $Focus = 91, [bool] $Menu = $false) {
  return @{
    Window = 90; FocusWindow = $Focus; ForegroundProcessId = 12; FocusProcessId = 12; FocusThreadId = 34
    ForegroundStableDuringRead = $true; GuiFocusQuerySucceeded = $true; CaretPresent = $true; KeyboardLayout = '0x04090409'
    FocusPresent = $Focus -ne 0; GuiMenuActive = $Menu; GuiMenuOwnerPresent = $false
  }
}

# Check the raw CSVs independently of the collector's timeline and warning logic.
# A reply can have the same millisecond timestamp as the corresponding ETW event.
function Assert-PassiveTipCapture($Path) {
  $samples = @(Import-Csv (Join-Path $Path 'win32.csv') | Where-Object event -ne 'change')
  $sequence = $samples.event -join ','
  Assert-True ($sequence -eq 'baseline,before,tip.reply,after,tip.reply') "Incomplete passive capture: $sequence"
  $target = $samples[0]
  $events = @(Import-Csv (Join-Path $Path 'events.csv') | Where-Object {
    $_.source -eq 'mozkey' -and $_.event -eq 'tip.focus.snapshot' -and
      $_.pid -eq $target.pid -and $_.tid -eq $target.tid
  })
  foreach ($index in 1,3) {
    $request = $samples[$index]
    $reply = $samples[$index + 1]
    $phase = $request.event
    foreach ($sample in $request,$reply) {
      Assert-True ($sample.pid -eq $target.pid -and $sample.tid -eq $target.tid) "Input target changed during $phase."
    }
    Assert-True ($reply.details -eq 'Acknowledged') "$phase did not receive a TIP acknowledgement."
    $matching = @($events | Where-Object { $_.utc -ge $request.utc -and $_.utc -le $reply.utc })
    Assert-True ($matching.Count -eq 1) "Expected one snapshot during $phase, found $($matching.Count)."
    # The Windows smoke test uses a known, focused, empty document in Notepad.
    $fields = $matching[0].details.Split(' ')
    Assert-True ($fields.Count -eq 5 -and $fields -contains 'document=1' -and $fields -contains 'context=1' -and
      $fields -contains 'hr=0' -and $fields -contains 'top_hr=0' -and
      ($fields -contains 'managed=0' -or $fields -contains 'managed=1')) "Unexpected $phase state: $fields"
  }
}

try {
  # Use the same CSV line numbers as the resident writer. Never extract a ZIP or echo details.
  Invoke-TestCase 'compare a stuck marker with recovery in one ZIP or two' {
    function New-Report($Name, $Rows, [int] $Lost = 0) {
      $dir = Join-Path $captureRoot $Name
      [void][IO.Directory]::CreateDirectory($dir)
      $evidence = @()
      $lines = @('utc,pid,tid,source,event_id,event,details')
      foreach ($row in $Rows) {
        $lines += "$($row.Time),12,34,resident,,toggle.down,private-value"
        $lines += "$($row.Time),12,$($row.Thread),resident,,marker,hkl=$($row.Layout) focus=true provider=unknown hklVsOpposite=unknown result=$($row.Result)"
        $evidence += @{ markerLine = $lines.Count; raw = @($lines.Count - 1); profile = @(); service = @(); keyboard = @(); openChange = @() }
      }
      [IO.File]::WriteAllLines("$dir/timeline.csv", [string[]]$lines)
      @{ schema = 1; markers = $evidence.Count; evidence = $evidence; eventsLost = $Lost; buffersLost = 0
         historyTruncated = $false; rejected = 0 } | ConvertTo-Json -Depth 5 | Set-Content "$dir/report.json"
      [IO.Compression.ZipFile]::CreateFromDirectory($dir,"$dir.zip")
      return "$dir.zip"
    }
    $a = @{ Time = '2026-12-18T01:00:00.000Z'; Thread = 34; Layout = '0x04090409'; Result = 'stuck' }
    $b = @{ Time = '2026-12-18T01:00:01.000Z'; Thread = 34; Layout = '0x04110411'; Result = 'works' }
    $one = New-Report 'both' @($a,$b)
    $first = New-Report '障害 記録' @($a) 1
    $next = New-Report 'recovered' @($b)
    $same = & $invokeCollector -Action Compare -FailureZip $one -RecoveryZip $one
    Assert-True ("$same" -match 'HKL.*0x04090409.*0x04110411' -and "$same" -match 'raw.*1 → 1' -and
      "$same" -notmatch 'private-value|欠落あり') 'Wrong same-file comparison.'
    $pair = & $invokeCollector -Action Compare -FailureZip $first -RecoveryZip $next
    Assert-True ("$pair" -match '欠落あり' -and "$pair" -match 'keyboard.*0 → 0') 'Ignored lost events or invented a key.'
    Assert-True (!$fakeControllerCalls.Count -and !(Test-Path $currentFile)) 'Offline comparison started a session.'
    $a.Result = 'ime-x'
    $ime = New-Report 'ime' @($a)
    $x = & $invokeCollector -Action Compare -FailureZip $ime -RecoveryZip $next
    Assert-True ("$x" -match 'ime-x') 'Ignored the IME X marker.'
    $dir = Join-Path $captureRoot 'ime'
    $csv = Join-Path $dir 'timeline.csv'
    [IO.File]::WriteAllText($csv, [IO.File]::ReadAllText($csv).Replace('toggle.down','toggle.up'))
    $misplaced = Join-Path $captureRoot 'wrong-event.zip'
    [IO.Compression.ZipFile]::CreateFromDirectory($dir, $misplaced)
    $caught = $false
    try { & $invokeCollector -Action Compare -FailureZip $misplaced -RecoveryZip $next } catch { $caught = $true }
    Assert-True $caught 'Counted an unrelated event as a press.'
    $b.Thread = 35
    $other = New-Report 'other' @($b)
    $b.Thread = 34
    $b.Time = $a.Time
    $early = New-Report 'early' @($b)
    $bad = Join-Path $captureRoot 'bad.zip'
    [IO.File]::WriteAllText($bad, 'private-value')
    foreach ($wrong in $other,$early,$first,$bad) {
      $errorRecord = $null
      try { & $invokeCollector -Action Compare -FailureZip $first -RecoveryZip $wrong } catch { $errorRecord = $_ }
      Assert-True ($errorRecord -and "$errorRecord" -notmatch 'private-value') 'Accepted unrelated evidence or exposed contents.'
    }
  }

  Invoke-TestCase 'a transient replacement failure keeps the old pointer readable until commit' {
    Write-TextFileAtomically $currentFile 'previous'
    $attempts = [Collections.Generic.List[string]]::new()
    function Publish-TextFile($Pending, $Path) {
      $attempts.Add([IO.File]::ReadAllText($Path))
      if ($attempts.Count -eq 1) { throw [IO.IOException]::new('busy', 0x80070497) }
      [IO.File]::Replace($Pending, $Path, [NullString]::Value)
    }

    $warnings = @(Write-TextFileAtomically $currentFile 'next' 3>&1)
    Assert-True (!$warnings.Count) 'A recovered write raised a warning.'
    Assert-True (($attempts -join ',') -eq 'previous,previous') 'The old pointer disappeared before commit.'
    Assert-True ([IO.File]::ReadAllText($currentFile) -eq 'next') 'The next capture was not published.'
  }

  Invoke-TestCase 'a persistent replacement failure preserves the pointer and reports the original error' {
    Write-TextFileAtomically $currentFile 'previous'
    foreach ($code in 0x80070497, 0x80070070, 0x80070498) {
      $attempts = [Collections.Generic.List[string]]::new()
      function Publish-TextFile($Pending, $Path) {
        $attempts.Add($Pending)
        throw [IO.IOException]::new('failed', $code)
      }
      $errorCode = $null
      $warnings = [Collections.Generic.List[string]]::new()
      function Write-Warning($Message) { $warnings.Add($Message) }
      try { Write-TextFileAtomically $currentFile 'next' }
      catch { $errorCode = $_.Exception.GetBaseException().HResult }
      $hex = '0x{0:X8}' -f $code
      Assert-True ($warnings.Count -eq 1 -and $warnings[0].Contains($hex) -and
        $warnings[0].Contains('current.txt')) 'Missing destination or HRESULT.'
      Assert-True (!$warnings[0].Contains($captureRoot) -and !$warnings[0].Contains('next')) 'Exposed a path or payload.'
      Assert-True ($errorCode -eq $code) 'The original failure was lost.'
      $expected = if ($code -eq 0x80070497) { 4 } else { 1 }
      Assert-True ($attempts.Count -eq $expected) 'Wrong retry policy for removal failure or disk full.'
      Assert-True ([IO.File]::ReadAllText($currentFile) -eq 'previous') 'Lost the previous capture.'
      if ($code -eq 0x80070498) {
        Assert-True ([IO.File]::ReadAllText($attempts[0]) -eq 'next') 'Lost the recovery copy.'
      } else {
        Assert-True (!(Test-Path -LiteralPath $attempts[0])) 'Left an unpublished temporary file.'
      }
    }
  }

  Invoke-TestCase 'each interop source compiles independently with Add-Type' {
    foreach ($typeName in @('Mozkey472Snapshot', 'Mozkey472FocusSafeKeys', 'Mozkey472Toggle')) {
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
    foreach ($interop in @([Mozkey472Snapshot], [Mozkey472FocusSafeKeys], [Mozkey472Toggle])) {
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

  # Only the target thread can provide evidence for this attempt. Keep Win32 evidence even without ETW.
  Invoke-TestCase 'the timeline orders the samples and matching ETW events without inventing missing input' {
    [IO.File]::WriteAllLines((Join-Path $captureRoot 'win32.csv'), @(
      'utc,pid,tid,source,event,details'
      '2026-12-12T01:00:00.000Z,12,34,win32,baseline,focus=1'
      '2026-12-12T01:00:01.000Z,12,34,win32,before,focus=1'
      '2026-12-12T01:00:03.000Z,12,34,win32,after,focus=1'
    ))
    $timeline = Join-Path $captureRoot 'timeline.csv'
    Export-InputTimeline $captureRoot
    $rows = @(Import-Csv $timeline)
    Assert-True (($rows.event -join ',') -eq 'baseline,before,after') 'Missing ETW must not be treated as a negative observation.'
    [IO.File]::WriteAllLines((Join-Path $captureRoot 'events.csv'), @(
      'utc,pid,tid,source,event,details,jst'
      '2026-12-12T01:00:00.050Z,12,34,windows-tsf,document_focus.change,,'
      '2026-12-12T01:00:02.000Z,12,34,mozkey,tip.keyboard.test_down,managed=0,'
      '2026-12-12T01:00:02.100Z,12,35,mozkey,tip.keyboard.down,,'
      '2026-12-12T01:00:02.200Z,13,34,mozkey,tip.keyboard.down,,'
      '2026-12-12T00:59:59.999Z,12,34,mozkey,tip.keyboard.down,,'
      '2026-12-12T01:00:03.001Z,12,34,mozkey,tip.keyboard.up,,'
    ))
    Export-InputTimeline $captureRoot
    $rows = @(Import-Csv $timeline)
    Assert-True (($rows.event -join ',') -eq 'baseline,document_focus.change,before,tip.keyboard.test_down,after') 'Events were misordered or wrongly attributed.'
    Assert-True ($rows[3].details -eq 'managed=0') 'Lost the pre-handler observation.'
  }

  # A late focus switch can precede the lock. Preserve only Windows metadata from
  # observed retry/exit threads. Their TIP replies must never validate the target.
  Invoke-TestCase 'failed comparison keeps labelled Windows context without borrowing another TIP reply' {
    $header = 'utc,pid,tid,source,event,details'
    [IO.File]::WriteAllLines((Join-Path $captureRoot 'win32.csv'), @(
      $header
      '2026-12-12T01:00:00.000Z,12,34,win32,baseline,'
      '2026-12-12T01:00:02.000Z,13,35,win32,target.retry,reason=ProcessChanged'
      '2026-12-12T01:00:03.000Z,14,36,win32,target.unavailable,reason=ProcessChanged'
    ))
    [IO.File]::WriteAllLines((Join-Path $captureRoot 'events.csv'), @(
      $header
      '2026-12-12T00:59:59.999Z,13,35,windows-tsf-msctf,too.early,'
      '2026-12-12T01:00:00.100Z,12,34,windows-tsf-msctf,thread_input_focus.stop,'
      '2026-12-12T01:00:00.200Z,13,35,windows-tsf-msctf,tip.activate.start,service=MozcCompatible'
      '2026-12-12T01:00:00.300Z,13,36,windows-tsf-msctf,wrong.thread,'
      '2026-12-12T01:00:01.000Z,13,35,mozkey,tip.keyboard.observation,tested=1 down=1 preserved=0 toggle=1'
      '2026-12-12T01:00:02.100Z,14,36,windows-tsf-msctf,thread_focus.gain.stop,'
      '2026-12-12T01:00:03.001Z,14,36,windows-tsf-msctf,too.late,'
    ))
    Export-InputTimeline $captureRoot
    $rows = @(Import-Csv (Join-Path $captureRoot 'timeline.csv'))
    Assert-True (($rows.event -join ',') -eq 'baseline,thread_input_focus.stop,tip.activate.start,target.retry,thread_focus.gain.stop,target.unavailable') 'Lost recovery evidence or mixed in unrelated events.'
    Assert-True ($rows[2].details -eq 'scope=context service=MozcCompatible' -and $rows[4].details -eq 'scope=context' -and !$rows[1].details) 'Failed to separate context from the original target.'
  }

  # A successful reply does not prove the decoder received a usable snapshot.
  # Use distinct states so a repeated first response cannot stand in for the second.
  Invoke-TestCase 'only one complete Mozkey snapshot per request permits comparison' {
    $header = 'utc,pid,tid,source,event,details'
    [IO.File]::WriteAllLines((Join-Path $captureRoot 'win32.csv'), @(
      $header
      '2026-12-12T01:00:00.000Z,12,34,win32,baseline,'
      '2026-12-12T01:00:01.000Z,12,34,win32,before,'
      '2026-12-12T01:00:01.100Z,12,34,win32,tip.reply,Acknowledged'
      '2026-12-12T01:00:11.000Z,12,34,win32,after,'
      '2026-12-12T01:00:11.100Z,12,34,win32,tip.reply,Acknowledged'
    ))
    $events = Join-Path $captureRoot 'events.csv'
    $before = 'hr=0 document=1 top_hr=0 context=1 managed=0'
    $after = 'hr=0 document=1 top_hr=0 context=1 managed=1'
    $first = "2026-12-12T01:00:01.000Z,12,34,mozkey,tip.focus.snapshot,$before"
    $last = "2026-12-12T01:00:11.100Z,12,34,mozkey,tip.focus.snapshot,$after"
    [IO.File]::WriteAllLines($events, @($header,$first,$last))
    Assert-True (@(Export-InputTimeline $captureRoot 3>&1).Count -eq 0) 'Rejected a pair on the inclusive time boundaries.'
    Assert-PassiveTipCapture $captureRoot
    Assert-True ((Export-InputTimeline $captureRoot -CheckTip 6>&1) -match '入力欄を確認') 'Valid TIP pair not reported.'
    # The same build must answer both requests. Do not label a mixed capture.
    $stock = '2026-12-12T01:00:01.000Z,12,34,mozkey,tip.diagnostic.build,version=10400 recovery=0'
    $end = $stock.Replace('01.000Z','11.100Z')
    foreach ($variant in '0','1') {
      $pair = @($stock,$end) -replace 'recovery=0',"recovery=$variant"
      [IO.File]::WriteAllLines($events, [string[]](@($header,$first,$last) + $pair))
      $status = Export-InputTimeline $captureRoot -CheckTip 6>&1
      $label = if ($variant -eq '1') { '#545 適用版' } else { '従来版' }
      Assert-True ("$status" -match "$label .*recovery=$variant") 'Did not identify the loaded diagnostic build.'
    }
    foreach ($invalid in @(
      @($stock), @($stock,$end,$end), @($stock,$end.Replace('recovery=0','recovery=1')),
      @($stock,$end.Replace(',34,',',35,')), @($stock,$end.Replace('11.100Z','10.999Z')),
      @($stock.Replace('10400','20000'),$end.Replace('10400','20000'))
    )) {
      [IO.File]::WriteAllLines($events, [string[]](@($header,$first,$last) + $invalid))
      $status = Export-InputTimeline $captureRoot -CheckTip 6>&1
      Assert-True ("$status" -match '診断版は未確認' -and "$status" -notmatch 'recovery=') 'Certified an ambiguous build.'
    }
    [IO.File]::WriteAllLines($events, @($header,$first,$last))
    $win = Join-Path $captureRoot 'win32.csv'
    $original = [IO.File]::ReadAllText($win)
    foreach ($invalid in $original.Replace('34,win32,tip.reply','35,win32,tip.reply'),
      $original.Replace('win32,after','win32,before'), $original.Replace('Acknowledged','Timeout')) {
      [IO.File]::WriteAllText($win, $invalid)
      Assert-True ((Export-InputTimeline $captureRoot -CheckTip 6>&1) -match '稼働は未確認') 'Trusted unrelated or repeated replies.'
    }
    [IO.File]::WriteAllText($win, $original)
    $timeline = Join-Path $captureRoot 'timeline.csv'
    $pair = @(Import-Csv $timeline | Where-Object event -eq 'tip.focus.snapshot')
    Assert-True ($pair.Count -eq 2 -and $pair[0].details -eq $before -and $pair[1].details -eq $after) 'Changed the evidence.'

    $cases = [ordered]@{
      'before request' = @($last.Replace('11.100Z','10.999Z'))
      'wrong source' = @($last.Replace('mozkey','windows-tsf'))
      'wrong thread' = @($last.Replace(',34,',',35,'))
      'duplicate' = @($last,$last)
      'incomplete' = @($last.Replace($after,'managed=1'))
      'invalid flag' = @($last.Replace('document=1','document=2'))
      'overflow' = @($last.Replace('top_hr=0','top_hr=2147483648'))
      'conflicting flags' = @($last.Replace('context=1','context=0'))
      'duplicate field' = @($last.Replace('document=1','managed=0'))
      'GetTop failed' = @($last.Replace($after,'hr=0 document=1 top_hr=-2147467259 context=0 managed=0'))
      'GetFocus failed' = @($last.Replace($after,'hr=-1 document=0 top_hr=1 context=0 managed=0'))
    }
    foreach ($case in $cases.GetEnumerator()) {
      [IO.File]::WriteAllLines($events, [string[]](@($header,$first) + $case.Value))
      $status = Export-InputTimeline $captureRoot -CheckTip 3>$null 6>&1
      Assert-True ($status -match '稼働は未確認') "Certified $($case.Key)."
      $warning = @(Export-InputTimeline $captureRoot 3>&1)
      Assert-True ($warning.Count -eq 1 -and $warning[0] -match 'after') "Invalid comparison for $($case.Key)."
      if ($case.Key -like '*failed') {
        $raw = @(Import-Csv $timeline | Where-Object event -eq 'tip.focus.snapshot')
        Assert-True ($raw.Count -eq 2 -and $raw[-1].details -match 'hr=-') 'Lost the HRESULT needed for diagnosis.'
      }
    }

    # A failed decode must not certify a previous run's CSV.
    $capture = @{ Path = $captureRoot; Manifest = [pscustomobject]@{ TipSnapshotRequested = $true; Symptom = 'X' } }
    $result = @(Complete-Capture $capture 3>$null 6>&1)
    Assert-True ($result -match '稼働は未確認') 'Used old events after failed decode.'

    # A single snapshot on the common edge cannot satisfy two requests.
    [IO.File]::WriteAllText($win, $original.Replace('11.000Z','01.100Z'))
    [IO.File]::WriteAllLines($events, @($header,$first.Replace('01.000Z','01.100Z')))
    Assert-True ((Export-InputTimeline $captureRoot -CheckTip 6>&1) -match '稼働は未確認') 'Reused one event.'
    [IO.File]::WriteAllText($win, $original)

    # Two events for one request must not satisfy the real Windows test.
    [IO.File]::WriteAllLines($events, @($header,$first,$last.Replace('11.100Z','01.050Z')))
    $failure = $null
    try { Assert-PassiveTipCapture $captureRoot } catch { $failure = $_ }
    Assert-True ($failure -and $failure.Exception.Message -match 'before, found 2') 'Two snapshots from the same request passed the smoke test.'

    # A successful query with no focused document is evidence, not an API error.
    $absent = $last.Replace($after,'hr=0 document=0 top_hr=1 context=0 managed=0')
    [IO.File]::WriteAllLines($events, @($header,$first,$absent))
    Assert-True (@(Export-InputTimeline $captureRoot 3>&1).Count -eq 0) 'Discarded a confirmed absence.'
    Assert-True ((Export-InputTimeline $captureRoot -CheckTip 6>&1) -match '応答あり.*入力欄は未確認') 'Confused absent document with absent TIP.'
  }

  # The same Raw Input and snapshot rows can correspond to different TIP paths.
  # Only a complete pair and the one summary sent with the final reply count.
  Invoke-TestCase 'distinguish no callback, an unrecognized key and an unavailable observation' {
    $header = 'utc,pid,tid,source,event,details'
    $samples = @(
      $header
      '2026-12-12T01:00:00.000Z,12,34,win32,baseline,'
      '2026-12-12T01:00:01.000Z,12,34,win32,before,'
      '2026-12-12T01:00:01.100Z,12,34,win32,tip.reply,Acknowledged'
      '2026-12-12T01:00:02.000Z,12,34,win32,toggle.down,vk=0x19 scan=0x1A flags=0x00'
      '2026-12-12T01:00:11.000Z,12,34,win32,after,'
      '2026-12-12T01:00:11.100Z,12,34,win32,tip.reply,Acknowledged'
    )
    $win32 = Join-Path $captureRoot 'win32.csv'
    [IO.File]::WriteAllLines($win32, $samples)
    $events = Join-Path $captureRoot 'events.csv'
    $first = '2026-12-12T01:00:01.000Z,12,34,mozkey,tip.focus.snapshot,hr=0 document=1 top_hr=0 context=1 managed=0'
    $last = $first.Replace('01.000Z','11.000Z')
    $summary = '2026-12-12T01:00:11.100Z,12,34,mozkey,tip.keyboard.observation,tested=1 down=0 preserved=0 toggle=0'
    $cases = @(
      @{ Rows = @($summary); Expect = '事前判定のみ.*切り替え候補なし' },
      @{ Rows = @($summary.Replace('down=0','down=1')); Expect = '事前判定・押下処理.*切り替え候補なし' },
      @{ Rows = @($summary.Replace('tested=1','tested=0')); Expect = '通知なし' },
      @{ Rows = @($summary.Replace('tested=1 down=0','tested=0 down=1').Replace('toggle=0','toggle=1')); Expect = '押下処理.*切り替え候補あり' },
      @{ Rows = @($summary.Replace('tested=1','tested=0').Replace('preserved=0','preserved=1')); Expect = '予約キー.*切り替え候補なし' },
      @{ Rows = @($summary.Replace('tested=1','tested=0').Replace('toggle=0','toggle=1')); Expect = '判定不能' },
      @{ Rows = @(); Expect = '判定不能' },
      @{ Rows = @($summary,$summary); Expect = '判定不能' },
      @{ Rows = @($summary.Replace('11.100Z','10.999Z')); Expect = '判定不能' },
      @{ Rows = @($summary.Replace(',34,',',35,')); Expect = '判定不能' },
      @{ Rows = @($summary.Replace('mozkey','windows-tsf')); Expect = '判定不能' },
      @{ Rows = @($summary,$first); Expect = '判定不能' }
    )
    foreach ($case in $cases) {
      [IO.File]::WriteAllLines($events, [string[]](@($header,$first,$last) + $case.Rows))
      $result = @(Export-InputTimeline $captureRoot -ObserveKeys 3>$null 6>&1)
      Assert-True ($result.Count -eq 1 -and $result[0] -is [Management.Automation.InformationRecord] -and
        $result[0].MessageData -match $case.Expect) "Expected $($case.Expect) for $($case.Rows), got $result"
    }
    [IO.File]::WriteAllLines($events, @($header,$first,$last,$summary))
    Assert-True (@(Export-InputTimeline $captureRoot 6>&1).Count -eq 0) 'Reported keyboard activity in passive mode.'
    $samples[-1] = $samples[-1].Replace('Acknowledged','NotAcknowledged')
    [IO.File]::WriteAllLines($win32, $samples)
    Assert-True ((Export-InputTimeline $captureRoot -ObserveKeys 6>&1) -match '判定不能') 'Trusted a failed reply.'
  }

  # A delayed HKL switch and a menu-only sample must not look like two switches.
  Invoke-TestCase 'layout summary follows the first stable sample through the last change' {
    $rows = [Collections.Generic.List[object]]::new()
    $state = New-InputState
    $start = [DateTime]::Parse('2026-12-18T08:06:40.269Z').ToUniversalTime()
    Add-InputSample $rows 'before' $state -Time $start
    $state.KeyboardLayout = '0x04110411'
    Add-InputSample $rows 'change' $state -Time $start.AddMilliseconds(33)
    Add-InputSample $rows 'change' $state -Time $start.AddMilliseconds(70)
    Add-InputSample $rows 'after' $state -Time $start.AddSeconds(10)
    $summary = @(Write-LayoutSummary $rows 6>&1)
    Assert-True ($summary.Count -eq 2 -and $summary[0] -match '33 ms.*0x04110411' -and
      $summary[1] -match '終了時.*0x04110411') 'Lost the delayed switch or reported a non-layout change.'
    $rows[-1].event = 'target.unavailable'
    Assert-True (@(Write-LayoutSummary $rows 6>&1).Count -eq 0) 'Compared a different target.'
  }

  # Only sleep advances virtual time. The menu opens and closes during the
  # observation, so neither boundary alone can satisfy the change assertions.
  foreach ($choice in '1', '2') {
    Invoke-TestCase "diagnosis $choice observes a transient menu over ten seconds" {
      $clock = @{ Ms = 0; UnlockedAt = $null; Closed = $false; Reads = 0 }
      function Read-DiagnosisChoice { $choice }
      function Get-ActiveTime {
        if (++$clock.Reads -gt 100000) { throw 'The clock stopped advancing.' }
        return [uint64][TimeSpan]::FromMilliseconds($clock.Ms).Ticks
      }
      function Start-Sleep($Milliseconds) {
        $clock.Ms += $Milliseconds
        if ($clock.Ms -gt 20000) { throw 'Diagnosis exceeded its time budget.' }
      }
      function Register-CaptureHotkeyListener { throw 'Diagnostic hotkeys would disturb the experiment.' }
      function Wait-SessionUnlock {
        Assert-True (($fakeControllerCalls -join ',') -eq 'start') 'ETW was not running at lock time.'
        $clock.UnlockedAt = $clock.Ms
        return $true
      }
      function Get-InputState {
        $elapsed = $clock.Ms - $clock.UnlockedAt
        $sample = New-InputState -Menu ($null -ne $clock.UnlockedAt -and $elapsed -ge 3000 -and $elapsed -lt 4000)
        if ($null -ne $clock.UnlockedAt) { $sample.KeyboardLayout = '0x04110411' }
        return $sample
      }
      function New-ToggleListener {
        if ($choice -ne '1') { throw 'The X path must never subscribe to keyboard input.' }
        $listener = [pscustomobject]@{}
        $listener | Add-Member ScriptMethod MarkPrompt {}
        $listener | Add-Member ScriptMethod Start {}
        $listener | Add-Member ScriptMethod Read {}
        $listener | Add-Member ScriptMethod Dispose { $clock.Closed = $true }
        return $listener
      }
      $messages = (& $invokeCollector -KeepFiles 3>&1 6>&1) -join ' '
      $rows = @(Import-Csv (Join-Path (Get-CurrentCapture).Path 'timeline.csv'))
      Assert-True (($fakeControllerCalls -join ',') -eq 'start,stop') 'Expected one ETW session.'
      Assert-True ($clock.UnlockedAt -eq 5000 -and $clock.Ms - $clock.UnlockedAt -eq 10000) 'Wrong setup or observation duration.'
      Assert-True (($rows.event -join ',') -eq 'baseline,unlock,before,change,change,after') 'Missing or spurious menu transition.'
      Assert-True ($rows[0].details -match 'layout=0x04090409' -and $rows[1].details -match 'layout=0x04110411') 'Mixed up the lock boundaries.'
      Assert-True ($rows[3].details -match 'menu=True' -and $rows[4].details -match 'menu=False') 'Wrong menu state or order.'
      Assert-True ($messages -match '終了時.*0x04110411') 'The console omitted the final HKL.'
      if ($choice -eq '1') {
        Assert-True ($clock.Closed -and $messages -match '左 Alt') 'Missing toggle instruction or cleanup.'
        Assert-True ($messages -notmatch '検出できませんでした') 'An empty input queue is not a failed operation.'
      } else {
        Assert-True ($messages -match '×' -and $messages -notmatch '左 Alt') 'The X path must observe without a toggle.'
      }
    }
  }

  # An unrelated unlock, a lock alone and a stop request must not prompt the operator.
  Invoke-TestCase 'session wait requires lock then unlock and always removes its subscription' {
    foreach ($stop in $false,$true) {
      $events = [Collections.Generic.Queue[string]]::new([string[]]@('SessionUnlock','SessionLock','SessionUnlock'))
      $state = @{ Removed = $false }
      function Register-ObjectEvent($InputObject, $EventName, $SourceIdentifier) {
        Assert-True ($EventName -eq 'SessionSwitch') 'Unexpected event.'
      }
      function Wait-Event($SourceIdentifier) {
        if ($events.Count -eq 1 -and $stop) { [IO.File]::WriteAllText($request,'') }
        if (-not $events.Count) { throw 'Wait missed the unlock.' }
        return [pscustomobject]@{
          SourceEventArgs = @{ Reason = $events.Dequeue() }; EventIdentifier = 1
          TimeGenerated = [DateTimeOffset]::Parse('2026-12-12T01:00:00Z').UtcDateTime.AddSeconds(3 - $events.Count)
        }
      }
      function Remove-Event {}
      function Unregister-Event { $state.Removed = $true }
      $request = Join-Path $captureRoot 'stop.request'
      $rows = [Collections.Generic.List[object]]::new()
      $ok = Wait-SessionUnlock $null $request $rows
      Assert-True ($ok -eq (-not $stop) -and $events.Count -eq 0) 'Stale unlock or STOP was ignored.'
      Assert-True $state.Removed 'Session event leaked after the attempt.'
      Assert-True ($rows.Count -eq 2 -and ($rows.event -join ',') -eq 'session.lock,session.unlock' -and
        $rows[0].utc -eq '2026-12-12T01:00:02.000Z') 'Lock and unlock must use notification times, excluding stale events.'
    }
  }

  # The operator finishes switching windows after the initial countdown.
  # A valid input field in the launcher must not become the comparison target.
  Invoke-TestCase 'wait for the requested app before announcing the lock' {
    $clock = @{ Ms = 0; LockedAt = $null }
    function Get-ActiveTime { [TimeSpan]::FromMilliseconds($clock.Ms).Ticks }
    function Start-Sleep($Milliseconds) {
      $clock.Ms += $Milliseconds
      if ($clock.Ms -gt 20000) { throw 'Waited past the target window.' }
    }
    function Get-InputState {
      $state = New-InputState
      if ($clock.Ms -lt 7500) { $state.ForegroundProcessId = $state.FocusProcessId = 13 }
      return $state
    }
    function Get-InputProcessName($ProcessId) { if ($ProcessId -eq 12) { 'Editor' } else { 'Launcher' } }
    function Wait-SessionUnlock { $clock.LockedAt = $clock.Ms; Write-Information 'lock-now'; return $true }
    function Watch-InputChanges { Get-InputState }
    $out = @(& $invokeCollector -Symptom A -TargetProcess editor.exe 3>$null 6>&1)
    Assert-True ($clock.LockedAt -eq 7500) 'Prompted before the editor had focus or missed the return.'
    Assert-True (($out -join ' ') -cmatch 'Editor.*PID=12.*lock-now') 'Did not show the selected app before lock.'
    $dest = Join-Path $captureRoot 'unpacked'
    [IO.Compression.ZipFile]::ExtractToDirectory((Join-Path $out[-1] 'diagnostics.zip'), $dest)
    $rows = @(Import-Csv (Join-Path $dest 'timeline.csv'))
    Assert-True (($rows.event -join ',') -eq 'baseline,unlock,before,after' -and !($rows.pid -ne '12')) 'Wrong app in comparison.'
    $info = Get-Content (Join-Path $dest 'capture.json') -Raw | ConvertFrom-Json
    Assert-True (!$info.PSObject.Properties['TargetProcess']) 'Shared the requested process name.'
  }

  # Neither an inaccessible name nor a similar name should trigger collection.
  foreach ($mode in 'mismatch','unknown','stop') {
    Invoke-TestCase "reject unconfirmed target before sampling: $mode" {
      $clock = @{ Ms = 0 }
      function Get-ActiveTime { [TimeSpan]::FromMilliseconds($clock.Ms).Ticks }
      function Start-Sleep($Milliseconds) {
        $clock.Ms += $Milliseconds
        if ($clock.Ms -gt 15000) { throw 'Target wait did not stop.' }
        if ($mode -eq 'stop' -and $clock.Ms -eq 6000) {
          [IO.File]::WriteAllText((Join-Path (Get-CurrentCapture).Path 'stop.request'), '')
        }
      }
      function Get-InputState { New-InputState }
      function Get-InputProcessName { if ($mode -ne 'unknown') { 'EditorHelper' } }
      function Wait-SessionUnlock { throw 'Prompted for lock with an unrelated baseline.' }
      function Request-InputSnapshot { throw 'Asked the wrong TIP.' }
      function New-ToggleListener { throw 'Recorded in the wrong process.' }
      $folder = & $invokeCollector -Symptom A -TipSnapshot -KeepFiles -NoLock:($mode -eq 'unknown') -TargetProcess Editor 3>$null
      if ($mode -eq 'stop') {
        Assert-True ($clock.Ms -eq 6000) 'Ignored Stop while waiting for the application.'
      } else {
        $rows = @(Import-Csv (Join-Path $folder 'timeline.csv'))
        $reason = if ($mode -eq 'unknown') { 'ProcessNameUnavailable' } else { 'TargetProcessMismatch' }
        Assert-True ($clock.Ms -eq 15000 -and $rows.Count -eq 1 -and $rows[0].event -eq 'target.unavailable' -and
          $rows[0].details.Contains("reason=$reason")) 'Wrong target reported as a baseline or missing reason.'
      }
      Assert-True (($fakeControllerCalls -join ',') -eq 'start,stop') 'Leaked ETW after abandoning target selection.'
    }
  }

  # Resolving a PID can race Stop. No lock or operation should be requested.
  Invoke-TestCase 'stop during process validation prevents the lock prompt' {
    function Get-InputState { New-InputState }
    function Wait-GuidedSnapshot { $true }
    function Get-InputProcessName {
      [IO.File]::WriteAllText((Join-Path (Get-CurrentCapture).Path 'stop.request'), '')
      return 'Editor'
    }
    function Wait-SessionUnlock { throw 'Prompted for lock after Stop.' }
    $null = & $invokeCollector -Symptom A -TargetProcess Editor
    Assert-True (($fakeControllerCalls -join ',') -eq 'start,stop') 'Leaked the trace after Stop.'
  }

  # A reused HWND is insufficient if its owner, thread or GUI state changed.
  Invoke-TestCase 'invalid or replaced targets suppress both sampling and the toggle prompt' {
    function Start-Sleep {}
    function Read-DiagnosisChoice { '1' }
    function Wait-SessionUnlock { $attempt.Unlocked = $true; return $true }
    function New-ToggleListener { throw 'Sampled outside the target.' }
    function Request-InputSnapshot { throw 'Requested a snapshot of an unrelated target.' }
    function Get-InputState {
      $state = New-InputState
      if ($attempt.Unlocked) {
        foreach ($key in $changes.Keys) { $state[$key] = $changes[$key] }
      }
      return $state
    }
    $cases = @{
      FocusMissing = @{ FocusPresent = $false; FocusWindow = 0 }
      FocusWindowChanged = @{ FocusWindow = 92 }
      WindowChanged = @{ Window = 92 }
      FocusThreadChanged = @{ FocusThreadId = 35 }
      FocusProcessMismatch = @{ FocusProcessId = 13 }
      ProcessChanged = @{ ForegroundProcessId = 13; FocusProcessId = 13 }
      GuiQueryFailed = @{ GuiFocusQuerySucceeded = $false; GuiFocusQueryError = 5; FocusPresent = $null }
      ForegroundUnstable = @{ ForegroundStableDuringRead = $false }
    }
    foreach ($reason in $cases.Keys) {
      $changes = $cases[$reason]
      $attempt = @{ Unlocked = $false }
      $output = (& $invokeCollector -KeepFiles -TipSnapshot 3>&1 6>&1) -join ' '
      $rows = @(Import-Csv (Join-Path (Get-CurrentCapture).Path 'timeline.csv'))
      Assert-True ($output -notmatch '左 Alt' -and $output -match $reason) "Expected a reason without a toggle prompt: $reason."
      Assert-True (($rows.event -join ',') -eq 'baseline,unlock,target.retry,target.unavailable') "Unexpected comparison steps: $reason."
      $details = $rows[-1].details
      Assert-True ($details -match "reason=$reason\b" -and $details -match 'layout=0x04090409') "Missing failure evidence: $reason."
      if ($reason -eq 'GuiQueryFailed') {
        Assert-True ($details -match '\bguiError=5\b') 'Lost the Windows error when the focus query failed.'
      }
    }
  }

  # A late return to the original field may be preceded by another field on the same thread.
  Invoke-TestCase 'a return after five seconds resumes diagnosis only in the original field' {
    $clock = @{ Ms = 0; Unlocked = $false; Requests = @() }
    function Get-ActiveTime { [uint64][TimeSpan]::FromMilliseconds($clock.Ms).Ticks }
    function Start-Sleep($Milliseconds) {
      $clock.Ms += $Milliseconds
      if ($clock.Ms -gt 20000) { throw 'The diagnosis did not finish after recovery.' }
    }
    function Wait-SessionUnlock { $clock.Unlocked = $true; $clock.Ms = 0; return $true }
    function Get-InputState {
      if (-not $clock.Unlocked) { return New-InputState }
      if ($clock.Ms -lt 6250) { return New-InputState -Focus 92 }
      $state = New-InputState
      $state.KeyboardLayout = '0x04110411'
      return $state
    }
    function Request-InputSnapshot($State) {
      Assert-True ($State.FocusWindow -eq 91) 'Queried the other field.'
      $clock.Requests += $clock.Ms
      return 'Acknowledged'
    }
    function New-ToggleListener {
      if ($clock.Ms -lt 6250) { throw 'Subscribed before the original field returned.' }
      $listener = [pscustomobject]@{}
      $listener | Add-Member ScriptMethod MarkPrompt {}
      $listener | Add-Member ScriptMethod Start {}
      $listener | Add-Member ScriptMethod Read {}
      $listener | Add-Member ScriptMethod Dispose {}
      return $listener
    }
    $output = (& $invokeCollector -KeepFiles -Symptom A -TipSnapshot 3>$null 6>&1) -join ' '
    $rows = @(Import-Csv (Join-Path (Get-CurrentCapture).Path 'timeline.csv'))
    Assert-True (($clock.Requests -join ',') -eq '6250,16250') 'Expected both TIP requests after the original field returned.'
    Assert-True ($output -match 'ロック前の空の入力欄.*左 Alt') 'Missing or misordered recovery and toggle prompts.'
    $expected = 'baseline,unlock,target.retry,before,tip.reply,after,tip.reply'
    Assert-True (($rows.event -join ',') -eq $expected) 'Lost the retry or comparison boundaries.'
    Assert-True ($rows[2].details -match 'reason=FocusWindowChanged') 'Did not identify the other field.'
    Assert-True ($rows[3].details -match 'layout=0x04110411') 'Lost the layout change on return.'
  }

  # Recovery is bounded and must yield to Stop or the original recording deadline.
  Invoke-TestCase 'a retry ends at the first applicable limit and preserves the last mismatch' {
    function Get-ActiveTime { [uint64][TimeSpan]::FromMilliseconds($clock.Ms).Ticks }
    function Start-Sleep($Milliseconds) {
      $clock.Ms += $Milliseconds
      if ($clock.Ms -gt 15000) { throw 'Waited past the recovery window.' }
      if ($endCondition -eq 'stop' -and $clock.Ms -eq 6000) { [IO.File]::WriteAllText($request, '') }
    }
    function Wait-SessionUnlock { return $true }
    function Get-InputState {
      if ($clock.Ms -lt 6000) { return New-InputState -Focus 0 }
      return New-InputState -Focus 92
    }
    foreach ($endCondition in 'timeout', 'deadline', 'stop') {
      $clock = @{ Ms = 0 }
      $request = Join-Path $captureRoot "$endCondition.request"
      $rows = [Collections.Generic.List[object]]::new()
      $deadline = if ($endCondition -eq 'deadline') { [TimeSpan]::FromSeconds(6).Ticks }
      $result = Wait-InputReturn $rows (New-InputState) $deadline $request
      Assert-True (($rows.event -join ',') -eq 'unlock,target.retry') 'Expected one retry.'
      Assert-True ($rows[1].details -match 'reason=FocusMissing') 'Lost the missing focus before the field changed.'
      if ($endCondition -eq 'timeout') {
        Assert-True ($clock.Ms -eq 15000 -and $result.FocusWindow -eq 92) 'Did not return the final state after 5 + 10 seconds.'
      } else {
        Assert-True ($clock.Ms -eq 6000 -and $null -eq $result) "Ignored $endCondition while waiting for the original field."
      }
    }
  }

  # The desktop may not have returned to the original field when the unlock notification arrives.
  Invoke-TestCase 'a delayed focus return preserves both the missing focus and the recovery' {
    $fixture = @{ Ticks = [uint64]0; Reads = 0 }
    function Get-ActiveTime { $fixture.Ticks += [TimeSpan]::FromMilliseconds(250).Ticks; $fixture.Ticks }
    function Start-Sleep {}
    function Wait-SessionUnlock { return $true }
    function Get-InputState {
      $fixture.Reads++
      if ($fixture.Reads -eq 2) { return New-InputState -Focus 0 }
      return New-InputState
    }
    [void](& $invokeCollector -KeepFiles -Symptom X 3>$null)
    $rows = @(Import-Csv (Join-Path (Get-CurrentCapture).Path 'timeline.csv'))
    Assert-True ($rows[1].event -eq 'unlock' -and $rows[1].details -match 'focus=False') 'Lost the first sample.'
    Assert-True ($rows[2].event -eq 'before' -and $rows[2].details -match 'focus=True') 'Missed the return to the same field.'
    Assert-True ($rows[-1].event -eq 'after') 'The comparison did not finish after recovery.'
  }

  # Check both the prompt seen by the operator and the evidence stored on disk.
  # No ETW rows are provided: each acknowledged request needs its own warning.
  foreach ($responses in @(
    @{ Before = 'SendFailed' },
    @{ Before = 'Acknowledged'; After = 'NotAcknowledged' },
    @{ Before = 'Acknowledged'; After = 'Acknowledged' }
  )) {
    $name = if ($responses.ContainsKey('After')) { "after $($responses.After)" } else { 'abort on missing initial reply' }
    Invoke-TestCase "TIP requests and toggle prompt: $name" {
      $clock = @{ Ticks = [uint64]0 }
      $calls = [Collections.Generic.List[string]]::new()
      $replies = [Collections.Generic.Queue[string]]::new()
      $replies.Enqueue($responses.Before)
      if ($responses.ContainsKey('After')) { $replies.Enqueue($responses.After) }
      function Get-ActiveTime { $clock.Ticks += [TimeSpan]::FromMilliseconds(500).Ticks; $clock.Ticks }
      function Start-Sleep {}
      function Wait-SessionUnlock { throw 'Control run waited for a lock.' }
      function Get-InputState { New-InputState }
      function Request-InputSnapshot {
        $calls.Add('tip')
        return $replies.Dequeue()
      }
      function New-ToggleListener {
        $calls.Add('prepare')
        $listener = [pscustomobject]@{}
        $listener | Add-Member ScriptMethod MarkPrompt {}
        $listener | Add-Member ScriptMethod Start { $calls.Add('listen') }
        $listener | Add-Member ScriptMethod Read {}
        $listener | Add-Member ScriptMethod Dispose { $calls.Add('disposed') }
        return $listener
      }
      $warnings = @(& $invokeCollector -KeepFiles -Symptom A -NoLock -TipSnapshot 3>&1 6>&1 | ForEach-Object {
        if ($_ -is [Management.Automation.InformationRecord] -and $_.MessageData -match '左 Alt') { $calls.Add('prompt') }
        if ($_ -is [Management.Automation.WarningRecord]) { $_.Message }
      })
      $rows = @(Import-Csv (Join-Path (Get-CurrentCapture).Path 'win32.csv'))
      $expectedCalls = if ($responses.ContainsKey('After')) { 'tip,prepare,listen,prompt,disposed,tip' } else { 'tip' }
      $expectedRows = if ($responses.ContainsKey('After')) { 'baseline,before,tip.reply,after,tip.reply' } else { 'baseline,before,tip.reply' }
      Assert-True (($calls -join ',') -eq $expectedCalls) "Wrong prompt or request order: $calls"
      Assert-True (($rows.event -join ',') -eq $expectedRows) "Lost a boundary or response: $($rows.event)"
      Assert-True ($rows[2].details -eq $responses.Before) 'Wrong pre-operation response.'
      if ($responses.ContainsKey('After')) { Assert-True ($rows[4].details -eq $responses.After) 'Wrong post-operation response.' }
      foreach ($phase in $responses.Keys) {
        $reason = if ($responses[$phase] -eq 'Acknowledged') { 'tip\.focus\.snapshot' } else { $responses[$phase] }
        $matching = @($warnings | Where-Object { $_ -match $phase -and $_ -match $reason })
        Assert-True ($matching.Count -eq 1) "Expected one $phase warning for $reason."
      }
    }
  }

  # Equal scan codes from two devices must stay distinguishable without leaking handles.
  Invoke-TestCase 'raw input sources are local to the operation' {
    $op = [Mozkey472Toggle+Operation]::new()
    $now = [DateTime]::UtcNow
    $a = $op.Accept(18,56,0,$now,[IntPtr]123456)
    $b = $op.Accept(18,56,0,$now,[IntPtr]654321)
    $c = $op.Accept(18,56,1,$now,[IntPtr]123456)
    Assert-True ($a.Source -eq 1 -and $b.Source -eq 2 -and $c.Source -eq 1) 'Source mismatch.'
    Assert-True ($a.Details -notmatch '123456') 'Leaked raw device handle.'
  }

  Invoke-TestCase 'model identifiers never include the instance or serial' {
    $model = [Mozkey472Toggle]::ModelFromPath('HID#VID_1234&PID_aBCd&MI_01#private-serial')
    Assert-True ($model -ceq 'VID_1234&PID_ABCD') 'Missing model or leaked device path.'
    Assert-True ([Mozkey472Toggle]::ModelFromPath('ACPI#private') -eq 'unknown') 'Assumed internal keyboard.'
  }

  # A single path is both the console result and the pipeline contract.
  Invoke-TestCase 'print the capture path once' {
    $out = @(& $invokeCollector -KeepFiles -Action Record -Minutes 1 -SnapshotsOnly 6>&1)
    $folder = (Get-CurrentCapture).Path
    Assert-True (@($out | Where-Object { "$_".Contains($folder) }).Count -eq 1 -and $out[-1] -eq $folder) 'Duplicate or missing path.'
  }

  Invoke-TestCase 'default bundle separates ETL and remains stopped after cleanup' {
    function Get-InputState { New-InputState }
    function Wait-GuidedSnapshot { $true }
    function Get-InputProcessName { 'Editor' }
    function Test-RecordingActive { $true }
    function Watch-InputChanges { New-InputState }
    $out = @(& $invokeCollector -Symptom A -Keyboard External -HardwareLayout US -NoLock 3>$null 6>&1)
    $folder = $out[-1]
    Assert-True (($out -join ' ') -match 'Editor.*PID=12') 'No app shown when using the default target.'
    Assert-True (($out -join ' ') -match 'External' -and ($out -join ' ') -match '0x04090409') 'Missing capture conditions.'
    Assert-True (((Get-ChildItem $folder -Name | Sort-Object) -join ',') -eq 'diagnostics.zip') 'Unexpected output files.'
    $private = Join-Path $captureRoot 'private' (Split-Path $folder -Leaf) 'events.etl'
    Assert-True ([IO.File]::ReadAllText($private) -eq 'fixture') 'Lost the original trace.'
    $dest = Join-Path $captureRoot 'unpacked'
    [IO.Compression.ZipFile]::ExtractToDirectory((Join-Path $folder 'diagnostics.zip'), $dest)
    $info = Get-Content (Join-Path $dest 'capture.json') -Raw | ConvertFrom-Json
    Assert-True ($info.KeyboardRequested -eq 'External' -and $info.HardwareLayoutRequested -eq 'US' -and !(Test-Path (Join-Path $dest 'events.etl'))) 'Keyboard missing or ETL included.'
    Assert-True (((Import-Csv (Join-Path $dest 'timeline.csv')).event -join ',') -eq 'baseline,before,after') 'Lost timeline.'
    [void](& $invokeCollector -KeepFiles -Action Stop)
    Assert-True (($fakeControllerCalls -join ',') -eq 'start,stop') 'Stopped a closed session twice.'
  }

  # Never replace a previous trace or advertise a ZIP next to an unseparated ETL.
  Invoke-TestCase 'a private trace collision keeps both originals' {
    $folder = Join-Path $captureRoot 'capture-test'
    $private = Join-Path $captureRoot 'private/capture-test'
    [void][IO.Directory]::CreateDirectory($folder)
    [void][IO.Directory]::CreateDirectory($private)
    foreach ($name in 'capture.json','complete.txt','events.etl') {
      [IO.File]::WriteAllText((Join-Path $folder $name), 'new')
    }
    [IO.File]::WriteAllText((Join-Path $private 'events.etl'), 'previous')
    $failed = $false
    try { Compress-Capture $folder } catch { $failed = $true }
    Assert-True ($failed -and !(Test-Path (Join-Path $folder 'diagnostics.zip'))) 'Published a mixed folder.'
    Assert-True ([IO.File]::ReadAllText((Join-Path $folder 'events.etl')) -eq 'new' -and
      [IO.File]::ReadAllText((Join-Path $private 'events.etl')) -eq 'previous') 'Overwrote a trace.'
  }

  Invoke-TestCase 'a missing or unstable target authorizes no shared ETW events' {
    $folder = & $invokeCollector -Action Record -SnapshotsOnly -Minutes 1 -KeepFiles
    function Get-ForegroundSnapshot {
      [ordered]@{ ForegroundStableDuringRead = $false; ForegroundProcessId = 12; FocusThreadId = 34 }
    }
    $null = Write-CaptureObservation $folder 'changing' 'Observed' 0
    [IO.File]::WriteAllLines("$folder/events.csv", [string[]]@(
      'utc,pid,tid,source,event_id,event,details,jst','t,12,34,mozkey,1,tip.focus.snapshot,document=1,j'))
    Compress-Capture $folder
    $dest = Join-Path $captureRoot 'check'
    [IO.Compression.ZipFile]::ExtractToDirectory("$folder/diagnostics.zip", $dest)
    Assert-True (@(Get-Content "$dest/events.csv").Count -eq 1) 'Unstable focus exposed a background event.'
  }

  Invoke-TestCase 'shared evidence is limited to stable target threads' {
    $folder = & $invokeCollector -Action Record -SnapshotsOnly -Minutes 1 -KeepFiles
    function Get-ForegroundSnapshot {
      [ordered]@{ ForegroundStableDuringRead = $true; ForegroundProcessId = 12; FocusThreadId = 34
        ForegroundApplication = 'personal'; InputServices = @('private'); PowerEvents = @(42) }
    }
    $file = Write-CaptureObservation $folder 'focus' 'Observed' 0
    $rows = @('utc,pid,tid,source,event_id,event,details,jst',
      't,12,34,mozkey,1,tip.focus.snapshot,document=1,j',
      't,12,35,mozkey,1,tip.focus.snapshot,wrongThread,j',
      't,13,34,mozkey,1,tip.focus.snapshot,otherApp,j')
    [IO.File]::WriteAllLines("$folder/events.csv", [string[]]$rows)
    [IO.File]::WriteAllLines("$folder/timeline.csv", [string[]]$rows)
    Compress-Capture $folder
    $dest = Join-Path $captureRoot 'check'
    [IO.Compression.ZipFile]::ExtractToDirectory("$folder/diagnostics.zip", $dest)
    foreach ($name in 'events.csv','timeline.csv') {
      $saved = @(Import-Csv "$dest/$name")
      Assert-True ($saved.Count -eq 1 -and $saved[0].details -eq 'document=1') "Unrelated events in $name."
    }
    $json = Get-Content (Join-Path $dest (Split-Path $file -Leaf)) -Raw
    Assert-True ($json -notmatch 'ForegroundApplication|InputServices|PowerEvents' -and $json -match 'FocusThreadId') 'Leaked local context.'
  }

  Invoke-TestCase 'ETW collision preserves the original status without stopping another trace' {
    $fakeStartCode = 183
    $failure = try { & $invokeCollector -Action Record -KeepFiles -Minutes 1 3>$null } catch { $_ }
    $folder = (Get-CurrentCapture).Path
    Assert-True ($failure.Exception.Message -match '183') 'The collision was not reported as a start failure.'
    Assert-True (($fakeControllerCalls -join ',') -eq 'start') 'Tried to stop another trace.'
    Assert-True (!(Test-Path -LiteralPath (Join-Path $folder 'events.etl'))) 'Invented an ETL.'
    Assert-True ((Get-Content (Join-Path $folder 'etw-start.txt')) -eq 'start_status=183') 'Lost the original error.'
  }

  # ETW has already stopped. A packaging error must reach the EXE without stopping it again.
  Invoke-TestCase 'failed ZIP export reports failure and preserves stopped state' {
    $errorRecord = $null
    $output = [Collections.Generic.List[string]]::new()
    try {
      & {
        function Compress-Capture($Path) { throw [IO.IOException]::new('Disk full', 0x80070070) }
        & $invokeCollector -Action Record -Minutes 1 6>&1 3>$null | ForEach-Object { $output.Add("$_") }
      }
    }
    catch { $errorRecord = $_ }
    Assert-True ($errorRecord -and $errorRecord.Exception.GetBaseException().HResult -eq 0x80070070) 'Swallowed the export error.'
    $capture = Get-CurrentCapture
    Assert-True ((Test-CaptureComplete $capture) -and (Test-Path (Join-Path $capture.Path 'events.etl'))) 'Lost the stopped trace.'
    Assert-True (!$output.Contains($capture.Path)) 'Advertised an incomplete bundle.'
    [void](& $invokeCollector -Action Stop)
    $zip = Join-Path $capture.Path 'diagnostics.zip'
    Assert-True (Test-Path -LiteralPath $zip) 'Stopped capture could not be saved again.'
    $digest = (Get-FileHash $zip).Hash
    [void](& $invokeCollector -Action Stop)
    Assert-True ((Get-FileHash $zip).Hash -eq $digest) 'Replaced a completed archive.'
    Assert-True (($fakeControllerCalls -join ',') -eq 'start,stop' -and $exported.Count -eq 1) 'Repeated ETW stop or decode.'
  }

  # A retry must follow the original encryption choice even in a new process.
  Invoke-TestCase 'only the lock owner retries an unfinished encrypted bundle' {
    $attempts = [Collections.Generic.List[bool]]::new()
    function Compress-Capture($Path, [switch] $Encrypt) {
      $attempts.Add($Encrypt.IsPresent)
      throw 'password mismatch'
    }
    try { & $invokeCollector -Action Record -SnapshotsOnly -Minutes 1 -Encrypt 3>$null }
    catch { Assert-True ("$_" -match 'password mismatch') 'Unexpected failure during recording.' }
    $lockHandle = Get-CaptureLock
    try { [void](& $invokeCollector -Action Stop) } finally { $lockHandle.Dispose() }
    Assert-True ($attempts.Count -eq 1) 'Raced the original writer.'
    $status = & $invokeCollector -Action Status 6>&1
    Assert-True ("$status" -match 'ZIP.*-Action Stop') 'No recovery instruction.'
    $failure = $null
    try { & $invokeCollector -Action Stop 3>$null } catch { $failure = $_ }
    Assert-True ("$failure" -match 'password mismatch' -and ($attempts -join ',') -eq 'True,True') 'Lost encryption or hid the retry failure.'
  }

  Invoke-TestCase 'bundle publication failure keeps raw files and the existing destination' {
    foreach ($name in 'capture.json','complete.txt','diagnostics.zip','marks-one.json') {
      [IO.File]::WriteAllText((Join-Path $captureRoot $name), $name)
    }
    $failed = $false
    try { Compress-Capture $captureRoot } catch { $failed = $true }
    Assert-True $failed 'Overwrote an existing archive.'
    $files = @(Get-ChildItem $captureRoot -File)
    Assert-True ($files.Count -eq 4) 'Missing originals or leftover temporary file.'
    foreach ($file in $files) {
      Assert-True ([IO.File]::ReadAllText($file.FullName) -eq $file.Name) 'Damaged original.'
    }
  }

  Invoke-TestCase 'an invalid initial target leaves a reason without registering input' {
    function Get-InputState { New-InputState -Focus 0 }
    function Wait-GuidedSnapshot { $true }
    function New-ToggleListener { throw 'Should not listen.' }
    $folder = & $invokeCollector -KeepFiles -Symptom A -NoLock 3>$null
    $rows = @(Import-Csv (Join-Path $folder 'timeline.csv'))
    Assert-True ($rows[-1].event -eq 'target.unavailable' -and $rows[-1].details -match 'reason=FocusMissing') 'Missing initial reason.'
  }

  # Moving a finished ZIP must not prevent the next capture or stop a stale session.
  Invoke-TestCase 'start again after moving the last archive' {
    $previous = & $invokeCollector -Action Record -Minutes 1 -SnapshotsOnly
    Move-Item -LiteralPath (Join-Path $previous 'diagnostics.zip') -Destination $testRoot
    $next = & $invokeCollector -Action Record -Minutes 1 -SnapshotsOnly
    Assert-True ($previous -ne $next -and (Test-Path (Join-Path $next 'diagnostics.zip'))) 'Could not start a new capture.'
    Assert-True ($fakeControllerCalls.Count -eq 0) 'Touched ETW after moving the archive.'
  }

  # A shareable bundle must not collect or remove an unrelated file.
  Invoke-TestCase 'leave unrelated JSON outside the archive' {
    $folder = & $invokeCollector -Action Record -Minutes 1 -SnapshotsOnly -KeepFiles
    $realMark = Write-CaptureObservation $folder 'baseline-after' 'Observed' 0 -ResultOnly
    $private = Join-Path $folder 'marks-private.json'
    [IO.File]::WriteAllText($private, 'private')
    Compress-Capture $folder
    $zip = [IO.Compression.ZipFile]::OpenRead((Join-Path $folder 'diagnostics.zip'))
    try {
      Assert-True ($zip.GetEntry([IO.Path]::GetFileName($realMark)) -and ![IO.File]::Exists($realMark)) 'Lost an actual observation.'
      Assert-True (!$zip.GetEntry('marks-private.json') -and [IO.File]::Exists($private)) 'Bundled or deleted a private file.'
    } finally { $zip.Dispose() }
  }

  Invoke-TestCase 'two identical keys on different devices exhaust the two-key limit' {
    $op = [Mozkey472Toggle+Operation]::new()
    $now = [DateTime]::UtcNow
    $null = $op.Accept(18,56,0,$now,[IntPtr]1)
    $null = $op.Accept(18,56,0,$now,[IntPtr]2)
    Assert-True ($null -eq $op.Accept(65,30,0,$now,[IntPtr]2)) 'Included a third key.'
  }

  # The codes are evidence. A right Alt or an unexpected extended key may be
  # exactly what Windows reported for the operator's left Alt and backquote.
  Invoke-TestCase 'retain both unexpected codes and the raw prefix on a single release' {
    $utc = [DateTime]::UtcNow
    foreach ($packet in @(
      @(0xa5, 0x38, 3, 'vk=0xA5 scan=0x38 flags=0x03'),
      @(0x19, 0x1a, 5, 'vk=0x19 scan=0x1A flags=0x05'),
      @(0xa4, 0x00, 1, 'vk=0xA4 scan=0x00 flags=0x01')
    )) {
      $sample = [Mozkey472Toggle+Operation]::new().Accept($packet[0], $packet[1], $packet[2], $utc)
      Assert-True ($sample -and $sample.Name -eq 'toggle.up' -and $sample.Utc -eq $utc) "Lost release: $packet"
      Assert-True ($sample.Details -ceq $packet[3]) "Changed the reported packet: $packet"
    }
  }

  # Identical make packets could be a repeat or two remapped keys. Preserve
  # both releases even if the codes change again on the way up.
  Invoke-TestCase 'two keys mapped to the same codes can produce two releases' {
    $operation = [Mozkey472Toggle+Operation]::new()
    $utc = [DateTime]::UtcNow
    $edges = @(
      $operation.Accept(0x19, 0x1a, 0, $utc)
      $operation.Accept(0x19, 0x1a, 0, $utc)
      $operation.Accept(0x19, 0x1a, 1, $utc)
      $operation.Accept(0x12, 0x38, 1, $utc)
    )
    Assert-True ($null -ne $edges[-1]) 'Lost the second release.'
    Assert-True (($edges.Name -join ',') -eq 'toggle.down,toggle.down,toggle.up,toggle.up') 'Wrong transition order.'
    Assert-True ($edges[-1].Details -ceq 'vk=0x12 scan=0x38 flags=0x01') 'Reconstructed the release from the press.'
    Assert-True $operation.Complete 'Still waiting after two releases.'
  }

  # Once a key is released, the next press belongs to another operation.
  # Also bound the sample when a release never arrives.
  foreach ($sequence in @(
    @{ Name = 'single key'; Down = 1; Up = 1 },
    @{ Name = 'one key still held'; Down = 2; Up = 1 },
    @{ Name = 'two keys still held'; Down = 2; Up = 0 }
  )) {
    Invoke-TestCase "ignore later input: $($sequence.Name)" {
      $operation = [Mozkey472Toggle+Operation]::new()
      $utc = [DateTime]::UtcNow
      $first = $operation.Accept(0x12, 0x38, 0, $utc)
      Assert-True ($first.Details -ceq 'vk=0x12 scan=0x38 flags=0x00') 'Lost the normal first press.'
      if ($sequence.Down -eq 2) {
        $second = $operation.Accept(0xc0, 0x29, 0, $utc)
        Assert-True ($second.Details -ceq 'vk=0xC0 scan=0x29 flags=0x00') 'Lost the normal second press.'
      }
      if ($sequence.Up) {
        Assert-True ($operation.Accept(0x12, 0x38, 1, $utc).Name -eq 'toggle.up') 'Lost the first release.'
      }
      # Repress the released key so the two-key limit cannot hide a missing stop.
      $next = if ($sequence.Up) { 0x12, 0x38 } else { 0x41, 0x1e }
      Assert-True ($null -eq $operation.Accept($next[0], $next[1], 0, $utc)) 'Leaked the next press.'
      Assert-True ($operation.Complete -and $null -eq $operation.Accept($next[0], $next[1], 1, $utc)) 'Leaked the next release.'
    }
  }

  # Only the first operation belongs to the requested comparison. A late read
  # must never add a key after the ten-second observation period.
  foreach ($scenario in @(
    @{ When = 'during'; Events = 'baseline,before,toggle.down,after' },
    @{ When = 'timeout'; Events = 'baseline,before,after' },
    @{ When = 'stopAfterFirst'; Events = 'baseline,before,toggle.down' }
  )) {
    $when = $scenario.When
    Invoke-TestCase "live input and saved events respect the observation window: $when" {
      $clock = @{ Ms = 0 }
      function Get-ActiveTime { [uint64][TimeSpan]::FromMilliseconds($clock.Ms).Ticks }
      function Start-Sleep($Milliseconds) { $clock.Ms += $Milliseconds }
      function Get-InputState { New-InputState }
      function New-ToggleListener {
        $listener = [pscustomobject]@{ Sent = $false }
        $listener | Add-Member ScriptMethod MarkPrompt {}
        $listener | Add-Member ScriptMethod Start {}
        $listener | Add-Member ScriptMethod Read {
          if ($this.Sent) { return }
          $this.Sent = $true
          $clock.Received = $clock.Ms
          if ($when -eq 'timeout') { $clock.Ms += 10000 }
          $op = [Mozkey472Toggle+Operation]::new()
          $op.Accept(0x19, 0x1a, 0, [DateTime]::UtcNow)
          if ($when -eq 'stopAfterFirst') {
            $op.Accept(0x19, 0x1a, 1, [DateTime]::UtcNow)
          }
        }
        $listener | Add-Member ScriptMethod Dispose {}
        return $listener
      }
      # Observe the stream while the clock is running. A summary at exit is too late.
      $live = [Collections.Generic.List[object]]::new()
      $result = @(& $invokeCollector -KeepFiles -Symptom A -NoLock 3>$null 6>&1 | ForEach-Object {
        if ($_ -is [Management.Automation.InformationRecord]) {
          if ($_.MessageData -match 'vk=0x') {
            $live.Add(@{ At = $clock.Ms; Line = $_.MessageData })
            # A second shell requests Stop while the first line is being printed.
            if ($when -eq 'stopAfterFirst' -and $live.Count -eq 1) {
              [IO.File]::WriteAllText((Join-Path (Get-CurrentCapture).Path 'stop.request'), '')
            }
          }
        } else { $_ }
      })
      Assert-True ($result.Count -eq 1 -and $result[0] -eq (Get-CurrentCapture).Path) 'Key output polluted the path result.'
      if ($when -ne 'timeout') {
        Assert-True ($live.Count -eq 1) "Expected one displayed event, got $($live.Count)."
        Assert-True ($live[0].At -eq $clock.Received) 'The operator did not see the key in the first poll.'
        Assert-True ($live[0].Line -match '押下.*vk=0x19 scan=0x1A flags=0x00') 'Displayed expected keys instead of measured input.'
      } else {
        Assert-True ($live.Count -eq 0) 'Displayed a late packet.'
      }
      foreach ($file in 'win32.csv', 'timeline.csv') {
        $rows = @(Import-Csv (Join-Path (Get-CurrentCapture).Path $file))
        Assert-True (($rows.event -join ',') -eq $scenario.Events) "Unexpected events in $file - $($rows.event)"
        if ($when -ne 'timeout') {
          Assert-True ($rows[2].details -ceq 'vk=0x19 scan=0x1A flags=0x00 device=unknown model=unknown') "Unexpected key metadata in $file."
        }
      }
    }
  }

  # A pending batch belongs in neither CSV if focus changes or the operator stops.
  foreach ($when in 'prepare','register','read','stop') {
    Invoke-TestCase "discard pending input on target loss or stop: $when" {
      $state = @{ Focus = 91; Closed = $false; Ticks = [uint64]0 }
      function Get-ActiveTime { $state.Ticks += [TimeSpan]::FromMilliseconds(250).Ticks; $state.Ticks }
      function Start-Sleep {}
      function Get-InputState { New-InputState -Focus $state.Focus }
      function New-ToggleListener {
        if ($when -eq 'prepare') { $state.Focus = 92 }
        $listener = [pscustomobject]@{}
        $listener | Add-Member ScriptMethod MarkPrompt {}
        $listener | Add-Member ScriptMethod Start {
          if ($when -eq 'prepare') { throw 'Started recording in the wrong field.' }
          if ($when -eq 'register') { $state.Focus = 92 }
        }
        $listener | Add-Member ScriptMethod Read {
          if ($when -eq 'register') { throw 'Read data from the wrong field.' }
          if ($when -eq 'stop') {
            [IO.File]::WriteAllText((Join-Path (Get-CurrentCapture).Path 'stop.request'), '')
          } else {
            $state.Focus = 92
          }
          [Mozkey472Toggle+Operation]::new().Accept(0x19, 0x1a, 0, [DateTime]::UtcNow)
        }
        $listener | Add-Member ScriptMethod Dispose { $state.Closed = $true }
        return $listener
      }
      $output = (& $invokeCollector -KeepFiles -Symptom A -NoLock 3>&1 6>&1) -join ' '
      Assert-True ($output -notmatch 'vk=0x|scan=0x') 'Displayed a discarded packet.'
      Assert-True $state.Closed 'Did not release the listener.'
      foreach ($file in 'win32.csv', 'timeline.csv') {
        $rows = @(Import-Csv (Join-Path (Get-CurrentCapture).Path $file))
        Assert-True (-not ($rows.event -like 'toggle.*')) "Saved a discarded batch in $file."
        if ($when -eq 'stop') {
          Assert-True (($rows.event -join ',') -eq 'baseline,before') 'Reported a comparison after Stop.'
        } else {
          Assert-True ($rows[-1].event -eq 'target.unavailable') 'Did not report the changed field.'
          Assert-True ($rows[-1].details -match 'reason=FocusWindowChanged') 'Lost the reason for aborting the comparison.'
        }
      }
      if ($when -in 'prepare','register') { Assert-True ($output -notmatch '左 Alt') 'Prompted in the wrong field.' }
    }
  }

  # External STOP may arrive while the diagnostic DLL handles the first request.
  Invoke-TestCase 'a stop during the first TIP request prevents the toggle prompt' {
    function Get-InputState { New-InputState }
    function Request-InputSnapshot {
      [IO.File]::WriteAllText((Join-Path (Get-CurrentCapture).Path 'stop.request'), '')
      return 'Acknowledged'
    }
    $output = (& $invokeCollector -KeepFiles -Symptom A -NoLock -TipSnapshot 3>&1 6>&1) -join ' '
    $rows = @(Import-Csv (Join-Path (Get-CurrentCapture).Path 'timeline.csv'))
    Assert-True ($output -notmatch '左 Alt' -and $rows.event -notcontains 'after') 'The operator was prompted after STOP.'
    Assert-True (($fakeControllerCalls -join ',') -eq 'start,stop') 'The interrupted trace was not stopped.'
  }

  Invoke-TestCase 'standalone snapshot never starts ETW' {
    $fakeStartCode = 5
    function Get-InputState { New-InputState }
    $snapshot = & $invokeCollector -Action Snapshot -KeepFiles -DelaySeconds 0
    Assert-True (Test-Path -LiteralPath $snapshot) 'The explicit snapshot was not saved.'
    Assert-True ($fakeControllerCalls.Count -eq 0) 'Snapshot tried to start ETW.'
  }
  Invoke-TestCase 'explicit snapshot recording never starts ETW' {
    $fakeStartCode = 5
    [void](& $invokeCollector -Action Record -Minutes 1 -SnapshotsOnly -KeepFiles)
    Assert-True ($fakeControllerCalls.Count -eq 0 -and (Get-CurrentCapture).Manifest.SnapshotsOnlyRequested) 'Limited capture attempted normal ETW recording.'
  }

  Invoke-TestCase 'quitting the menu leaves the previous capture unchanged' {
    function Read-DiagnosisChoice { 'q' }
    [void](& $invokeCollector)
    Assert-True ($fakeControllerCalls.Count -eq 0 -and -not [IO.File]::Exists($currentFile)) 'Quit started a trace.'
  }

  foreach ($provider in 'mozkey_enable', 'windows_tsf_enable', 'windows_tsf_ui_enable') {
    Invoke-TestCase "normal ETW recording rejects $provider failure" {
      function Get-ActiveTime { throw 'Reproduction was offered without all providers.' }
      $fakeStartOutput = @('start_status=0', 'mozkey_enable=0', 'windows_tsf_enable=0', 'windows_tsf_ui_enable=0') -replace "^$provider=0$", "$provider=5"
      $failure = try { Invoke-Recording -KeepFiles -Minutes 1 3>$null } catch { $_ }
      Assert-True ($failure.Exception.Message -match "ETW.*$provider=5") 'The failed provider was not explained.'
      Assert-True (($fakeControllerCalls -join ',') -eq 'start,stop') 'The owned session was not closed.'
    }
  }

  foreach ($field in '', 'windows_tsf_enable=invalid', 'windows_tsf_ui_enable=0') {
    Invoke-TestCase "normal ETW recording rejects a missing, invalid or duplicate status ($field)" {
      function Get-ActiveTime { throw 'Reproduction was offered with an invalid start report.' }
      $fakeStartOutput = @('start_status=0', 'mozkey_enable=0', 'windows_tsf_ui_enable=0', $field)
      $failure = try { Invoke-Recording -KeepFiles -Minutes 1 3>$null } catch { $_ }
      Assert-True ($failure.Exception.Message -match 'ETW.*windows_tsf') 'The invalid status was not explained.'
      Assert-True (($fakeControllerCalls -join ',') -eq 'start,stop') 'The owned session was not closed.'
    }
  }
  Invoke-TestCase 'a required Mozkey trace stops before reproduction when ETW is unavailable' {
    function Get-ActiveTime { throw 'Reproduction was offered without the Mozkey trace.' }

    foreach ($scenario in @(@(5, 0, 'start_status=5', 'start'), @(0, 5, 'mozkey_enable=5', 'start,stop'))) {
      $fakeStartCode, $fakeMozkeyEnableCode, $status, $expectedCalls = $scenario
      $fakeControllerCalls.Clear()
      $failure = try { Invoke-Recording -KeepFiles -Minutes 1 -RequireEtw 3>$null } catch { $_ }
      Assert-True ($failure.Exception.Message -match 'ETW.*5') 'The ETW failure was not explained.'
      $capture = Get-CurrentCapture
      Assert-True ((Get-Content (Join-Path $capture.Path 'etw-start.txt')) -contains $status) 'The ETW failure details were lost.'
      Assert-True (Test-Path (Join-Path $capture.Path 'complete.txt')) 'The failed capture did not finalize.'
      Assert-True (($fakeControllerCalls -join ',') -eq $expectedCalls) 'The collector handled the ETW session incorrectly.'
    }
  }

  Invoke-TestCase 'provider rollback that already stopped does not stop by name' {
    $fakeStartOutput = @('start_status=0', 'mozkey_enable=0', 'windows_tsf_enable=5', 'windows_tsf_ui_enable=0', 'stop_status=0')
    $failure = try { Invoke-Recording -KeepFiles -Minutes 1 3>$null } catch { $_ }
    Assert-True ($failure.Exception.Message -match 'ETW.*windows_tsf_enable=5') 'Provider failure was not reported.'
    Assert-True (($fakeControllerCalls -join ',') -eq 'start') 'Stopped a session that was already rolled back.'
  }

  foreach ($loss in 'events_lost=1 log_buffers_lost=0', 'events_lost=0 log_buffers_lost=2', 'events_lost=0', 'events_lost=-1 log_buffers_lost=0') {
    Invoke-TestCase "ETW loss is reported as incomplete ($loss)" {
      $fixture = Initialize-TraceFixture 'start_status=0'
      $fakeStopOutput = @('control_status=0', $loss)
      $warnings = @(Close-EtwSession $fixture 3>&1)
      Assert-True (($warnings -join ' ') -match '不完全') 'Incomplete ETW was not explained.'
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
    $file = Write-CaptureObservation $captureRoot 'unlock-a-stuck' 'SymptomConfirmed' 0 -TipSnapshot
    $mark = Get-Content -LiteralPath $file -Raw | ConvertFrom-Json
    Assert-True ($mark.TipSnapshotStatus -eq 'Acknowledged' -and $mark.TipSnapshotUtc) 'The marker lost the TIP response.'
    Assert-True ($mark.OperatorResult -eq 'SymptomConfirmed') 'The operator result was changed.'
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
  # A standalone export must not change the current recording or collect adjacent files.
  Invoke-TestCase 'encryption rejects incompatible options before starting collection' {
    foreach ($options in @(@{ Action = 'Record'; KeepFiles = $true }, @{ Action = 'Mark' }, @{ Action = 'Status' })) {
      $caught = $null
      try { & $invokeCollector @options -Encrypt } catch { $caught = $_ }
      Assert-True ($caught -and "$caught" -match '\-Encrypt' -and !$fakeControllerCalls.Count) 'Invalid encryption options reached the collector.'
    }
  }

  Invoke-TestCase 'an unavailable encryption provider cannot leave a plaintext ZIP' {
    $package = @{ ArchiveLibrary = 'invalid' }
    function Get-ArchivePassword { throw 'cancelled' }
    $caught = $null
    try { & $invokeCollector -Action Record -SnapshotsOnly -Minutes 1 -Encrypt 3>$null } catch { $caught = $_ }
    Assert-True ($caught -and !(Get-ChildItem $captureRoot -Recurse -Filter '*.zip')) 'Published plaintext after failure.'
    Assert-True ((Get-CurrentCapture).Manifest.Encrypt) 'Interrupted recording lost its encryption policy.'
  }

  Invoke-TestCase 'Snapshot publishes one JSON file and respects KeepFiles' {
    function Get-ForegroundSnapshot { return [ordered]@{ FocusPresent = $true } }
    [IO.File]::WriteAllText($currentFile, 'active')
    $zip = & $invokeCollector -Action Snapshot -Step sample -DelaySeconds 0
    Assert-True ((Split-Path $zip -Leaf) -eq 'diagnostics.zip') 'No standalone ZIP.'
    Assert-True (@(Get-ChildItem (Split-Path $zip) -File).Count -eq 1) 'Loose snapshot remained.'
    $archive = [IO.Compression.ZipFile]::OpenRead($zip)
    try {
      Assert-True ($archive.Entries.Count -eq 1 -and $archive.Entries[0].Name -like 'snapshot-*-sample-*.json') 'Wrong archive contents.'
      $reader = [IO.StreamReader]::new($archive.Entries[0].Open())
      try { $mark = $reader.ReadToEnd() | ConvertFrom-Json } finally { $reader.Dispose() }
      Assert-True ($mark.FocusPresent -and $mark.Step -eq 'sample') 'Lost snapshot fields.'
    } finally { $archive.Dispose() }
    $raw = & $invokeCollector -Action Snapshot -KeepFiles -DelaySeconds 0
    Assert-True ((Split-Path $raw -Leaf) -like 'snapshot-*.json' -and (Test-Path $raw)) 'KeepFiles ignored.'
    Assert-True ([IO.File]::ReadAllText($currentFile) -eq 'active' -and !$fakeControllerCalls.Count) 'Changed session state.'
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

    [void](Invoke-Recording -KeepFiles -Minutes 120 -Guided -SnapshotDelay 0 3>$null)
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

    [void](Invoke-Recording -KeepFiles -Minutes 120 -FocusSafe -RequireEtw 3>$null)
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

    [void](& $invokeCollector -KeepFiles -Action Watch 3>$null)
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

  # Snapshot-only Watch must finish without any native executable or build record.
  Invoke-TestCase 'watch can stop with no observation or native tools' {
    $nativeBuildScript = Join-Path $testRoot 'missing-build-script.ps1'
    $controller = Join-Path $testRoot 'missing-controller.exe'
    $decoder = Join-Path $testRoot 'missing-decoder.exe'
    $keys = [pscustomobject]@{ Disposed = $false }
    $keys | Add-Member -MemberType ScriptMethod -Name Read -Value { [pscustomobject]@{ Number = 11 } }
    $keys | Add-Member -MemberType ScriptMethod -Name Dispose -Value { $this.Disposed = $true }
    function Register-CaptureHotkeyListener { return $keys }
    function Get-ActiveTime { throw 'Watch imposed a deadline without a duration.' }
    [void](& $invokeCollector -KeepFiles -Action Watch -SnapshotsOnly)
    $capture = Get-CurrentCapture
    Assert-True ($keys.Disposed -and (Test-Path (Join-Path $capture.Path 'complete.txt'))) 'Stopping Watch did not finish.'
    Assert-True ((Get-ObservationIndex $capture.Path).Count -eq 0) 'Stopping Watch produced a symptom outcome.'
    Assert-True ($fakeControllerCalls.Count -eq 0) 'Snapshot-only Watch started a native controller.'
  }

  $imeWatchScenarios = @(
    @{
      Name = 'IME X watch records repeated observations and finishes only with the stop key'
      Keys = @(8, 9, 8, 11)
      Steps = @('ime-x-absent', 'ime-x-present', 'ime-x-absent')
      SnapshotsOnly = $false
      ControllerCalls = 'start,stop'
    }
    @{
      Name = 'IME X watch keeps a single observed state without inferring the other state'
      Keys = @(9, 11)
      Steps = @('ime-x-present')
      SnapshotsOnly = $true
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
      function Get-ForegroundSnapshot($WaitSeconds) {
        Assert-True ($WaitSeconds -eq 0) 'IME X watch delayed the foreground snapshot.'
        return [ordered]@{ SnapshotUtc = '2026-12-04T15:05:01.0000000+00:00'; FocusPresent = $true }
      }

      [void](& $invokeCollector -KeepFiles -Action WatchImeX -SnapshotsOnly:$scenario.SnapshotsOnly 3>$null)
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
    try { Invoke-Recording -KeepFiles -Minutes 1 -FocusSafe } catch { $failure = $_ }
    Assert-True ($failure -and $failure.Exception.Message -eq 'fake registration failure') 'The registration error was hidden.'
    Assert-True ($fakeControllerCalls.Count -eq 0) 'ETW started without hotkeys.'
    Assert-True (-not (Test-Path -LiteralPath $currentFile)) 'A capture was published without hotkeys.'
  }

  Invoke-TestCase 'a focus-safe recording stopped without a result does not record a negative observation' {
    $keys = [pscustomobject]@{ Disposed = $false }
    $keys | Add-Member -MemberType ScriptMethod -Name Read -Value { throw 'The deadline was ignored.' }
    $keys | Add-Member -MemberType ScriptMethod -Name Dispose -Value { $this.Disposed = $true }
    function Register-CaptureHotkeyListener { return $keys }
    [void](Invoke-Recording -KeepFiles -Minutes 1 -SnapshotsOnly -FocusSafe 3>$null)
    $capture = Get-CurrentCapture
    Assert-True ($keys.Disposed -and (Test-Path (Join-Path $capture.Path 'complete.txt'))) 'Timeout did not finish.'
    Assert-True (@(Get-ChildItem -LiteralPath $capture.Path -Filter 'marks-*.json').Count -eq 0) 'An outcome was inferred from timeout.'
  }

  # Real Windows only. Exercise both requests without sending a shortcut or locking the PC.
  if ($NativeTip) {
    Invoke-TestCase 'the installed TIP emits one complete snapshot per passive request' {
      $paths = @(& $collector -KeepFiles -Symptom X -NoLock -TipSnapshot -DelaySeconds 10 -WarningAction Stop)
      Assert-PassiveTipCapture $paths[-1]
    }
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
