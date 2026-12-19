[CmdletBinding(DefaultParameterSetName = 'Suite')]
param(
  [Parameter(ParameterSetName = 'Suite')]
  [string] $CollectorRoot = (Join-Path $PSScriptRoot '..'),

  [Parameter(Mandatory, ParameterSetName = 'Case')]
  [int] $Mode,

  [Parameter(Mandatory, ParameterSetName = 'Case')]
  [string] $Bundle
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if (-not $IsLinux) { throw 'This test uses a Linux Win32 shim and requires a C++23 compiler.' }

$cases = @(
  @{ Name = 'normal stop'; Mode = 0; Warning = ''; Parked = $false }
  @{ Name = 'post rejected with worker idle'; Mode = 1; Warning = 'Windows エラー 1816'; Parked = $true }
  @{ Name = 'post accepted with worker stalled'; Mode = 2; Warning = '1秒以内'; Parked = $true }
  @{ Name = 'one unregister call rejected'; Mode = 3; Warning = '解除.*Windows エラー 5'; Parked = $false; RejectUnregister = $true }
  @{ Name = 'post and ETW stop both rejected'; Mode = 4; Warning = 'Windows エラー 1816'; Parked = $true; RejectEtw = $true }
  @{ Name = 'startup registration and rollback rejected'; Mode = 5; RejectStartup = $true }
  @{ Name = 'record one operation when neither code matches'; Mode = 6; Input = 'A' }
  @{ Name = 'an existing keyboard registration is not replaced'; Mode = 7; Input = 'A'; Failure = '登録済み'; RegistrationCalls = 0 }
  @{ Name = 'a read failure releases Raw Input'; Mode = 8; Input = 'A'; Failure = 'GetRawInputData'; RegistrationCalls = 2 }
  @{ Name = 'the focused TIP acknowledges only the first request'; Mode = 9; Input = 'X'; TipSnapshot = $true }
  @{ Name = 'pair TIP requests around separate Raw Input reads'; Mode = 10; Input = 'A'; TipSnapshot = $true }
)

function Assert-True($Condition, $Message) {
  if (-not $Condition) { throw $Message }
}

function Start-Process {
  param($FilePath, $ArgumentList, $WindowStyle, $RedirectStandardOutput,
    $RedirectStandardError, [switch] $PassThru, [switch] $Wait)

  # The launcher and decoder still run as real processes. Linux lacks WindowStyle.
  [void] $PSBoundParameters.Remove('WindowStyle')
  Microsoft.PowerShell.Management\Start-Process @PSBoundParameters
}

function Initialize-ShutdownProbe($Bundle) {
  Add-Type -LiteralPath (Join-Path $PSScriptRoot 'fixtures/MozkeyShutdownProbe.cs')

  $interop = Join-Path $Bundle 'interop'
  foreach ($file in 'Mozkey472FocusSafeKeys.cs', 'Mozkey472Snapshot.cs', 'Mozkey472Toggle.cs') {
    Add-Type -LiteralPath (Join-Path $interop $file)
  }
  $shim = Join-Path (Split-Path -Parent $Bundle) 'win32.so'
  [MozkeyShutdownProbe]::Load($shim, [Mozkey472FocusSafeKeys].Assembly, [Mozkey472Snapshot].Assembly, [Mozkey472Toggle].Assembly)
}

function Assert-StartupRollback($CaptureRoot, $Failure) {
  Assert-True ($null -ne $Failure) 'Watch succeeded despite the failed F11 registration.'
  Assert-True ($Failure.Message -match 'F11.*Windows エラー 1409') 'The F11 registration error was lost.'
  Assert-True ($Failure.Message -match '解除.*Windows エラー 5\b') "The F9 rollback error was lost: $($Failure.Message)"
  Assert-True ([MozkeyShutdownProbe]::UnregisterCalls() -eq 1) 'The worker did not try to release the registered F9 key.'
  Assert-True (-not [IO.File]::Exists((Join-Path $CaptureRoot 'current.txt'))) 'Watch published a capture without hotkeys.'
  Assert-True (@(Get-ChildItem -LiteralPath $CaptureRoot -Recurse -Filter 'events.etl').Count -eq 0) 'Watch started ETW without hotkeys.'
}

function Assert-ShutdownTiming($Bundle) {
  $stopUptime = [IO.File]::ReadAllText((Join-Path $Bundle 'etw-stop-uptime'))
  $stopTime = [decimal]::Parse($stopUptime, [Globalization.CultureInfo]::InvariantCulture) * 1000
  $postTime = [MozkeyShutdownProbe]::PostTimeMilliseconds()
  $elapsed = $stopTime - $postTime

  # Allow for scheduler delay, the warning, and launching the ETW controller.
  $limitMilliseconds = 1800
  $withinLimit = $postTime -gt 0 -and $elapsed -ge 0 -and $elapsed -lt $limitMilliseconds
  Assert-True $withinLimit "ETW stop began $elapsed ms after the stop request (limit $limitMilliseconds ms including scheduling allowance)."
}

function Invoke-WatchCase($Case, $Bundle) {
  $collector = Join-Path $Bundle 'Collect-MozkeyTrace.ps1'
  $rejectEtw = Join-Path $Bundle 'reject-etw-stop'
  $etwRejected = $Case['RejectEtw']
  if ($etwRejected) { [IO.File]::WriteAllText($rejectEtw, '') }

  $output = [Collections.Generic.List[object]]::new()
  $failure = $null
  try {
    & $collector -KeepFiles -Action Watch 3>&1 6>$null | ForEach-Object { $output.Add($_) }
  } catch {
    $failure = $_.Exception
  }

  $captures = Join-Path $Bundle 'captures'
  $lock = [IO.File]::Open((Join-Path $captures 'record.lock'), 'Open', 'Write', 'None')
  $lock.Dispose()
  if ($Case['RejectStartup']) {
    Assert-StartupRollback $captures $failure
    return
  }

  $capture = Join-Path $captures ([IO.File]::ReadAllText((Join-Path $captures 'current.txt')).Trim())
  $marks = @(Get-ChildItem -LiteralPath $capture -Filter 'marks-*.json')
  Assert-True ($marks.Count -eq 1) 'One F9 press must save exactly one observation.'
  $mark = [IO.File]::ReadAllText($marks[0].FullName) | ConvertFrom-Json
  Assert-True ($mark.Step -eq 'symptom-observed' -and $mark.OperatorResult -eq 'Observed') 'The symptom observation was lost.'
  Assert-True ($mark.SnapshotStatus -eq 'Captured' -and $mark.FocusPresent) 'The foreground snapshot was lost.'
  Assert-True ([IO.File]::Exists((Join-Path $capture 'events.etl'))) 'The raw ETW trace was lost.'

  $complete = Join-Path $capture 'complete.txt'
  $csv = Join-Path $capture 'events.csv'
  if ($etwRejected) {
    Assert-True ($failure -and $failure.Message -like '*ETW を停止できませんでした*') 'Watch did not report the ETW stop failure.'
    Assert-True (-not [IO.File]::Exists($complete) -and -not [IO.File]::Exists($csv)) 'Watch completed an unstopped trace.'
    Assert-True ([IO.File]::ReadAllText((Join-Path $capture 'etw-stop.txt')) -match 'control_status=5') 'The failed stop result was lost.'
  } else {
    if ($failure) { throw "Watch failed after saving the observation: $($failure.Message)" }
    Assert-True ($output.Contains($capture)) 'Watch did not return the saved capture path.'
  }

  Assert-True ([MozkeyShutdownProbe]::PostCalls() -eq 1) 'Dispose did not post exactly one stop message.'
  $warning = @($output | Where-Object { $_ -is [Management.Automation.WarningRecord] } | ForEach-Object Message) -join ' '
  if ($Case.Warning) {
    Assert-True ($warning -match $Case.Warning) "The expected shutdown warning was missing: $warning"
  } else {
    Assert-True (-not $warning) "Unexpected shutdown warning: $warning"
  }

  $f9 = 1 -shl 9
  if ($Case.Parked) {
    Assert-ShutdownTiming $Bundle
    $watchKeys = $f9 -bor (1 -shl 11)
    Assert-True ([MozkeyShutdownProbe]::Registrations() -eq $watchKeys) 'The fixture did not hold the worker through ETW cleanup.'
    [MozkeyShutdownProbe]::ResumeWorker()
    $released = [Threading.SpinWait]::SpinUntil([Func[bool]] { [MozkeyShutdownProbe]::Registrations() -eq 0 }, 1000)
    Assert-True $released 'The registered hotkeys remained after the worker resumed.'
  } elseif ($Case['RejectUnregister']) {
    Assert-True ([MozkeyShutdownProbe]::Registrations() -eq $f9) 'The fixture must reject F9 unregistration and release F11.'
  } else {
    Assert-True ([MozkeyShutdownProbe]::Registrations() -eq 0) 'The worker left its hotkeys registered.'
  }
  Assert-True ([MozkeyShutdownProbe]::UnregisterCalls() -eq 2) 'The owner did not attempt to release both hotkeys.'

  if ($etwRejected) {
    Remove-Item -LiteralPath $rejectEtw
    Assert-True ((& $collector -Action Stop) -eq $capture) 'The capture could not be finished with Stop.'
  }
  Assert-True ([IO.File]::Exists($complete)) 'The capture has no completion marker.'
  $events = @(Import-Csv -LiteralPath $csv)
  $converted = $events.Count -eq 1 -and $events[0].event -eq 'fixture' -and $events[0].jst -like '*+09:00'
  Assert-True $converted 'ETW was not converted and published after stopping.'
}

function Invoke-IsolatedCase($Case, $Bundle) {
  $start = [Diagnostics.ProcessStartInfo]::new((Join-Path $PSHOME 'pwsh'))
  $start.UseShellExecute = $false
  foreach ($argument in '-NoProfile', '-File', $PSCommandPath, '-Mode', [string] $Case.Mode, '-Bundle', $Bundle) {
    $start.ArgumentList.Add($argument)
  }
  $timeoutSeconds = 15
  $process = [Diagnostics.Process]::Start($start)
  try {
    if (-not $process.WaitForExit($timeoutSeconds * 1000)) {
      throw "FAIL $($Case.Name) - test process did not finish within $timeoutSeconds seconds."
    }
    return $process.ExitCode
  } finally {
    try {
      if (-not $process.HasExited) {
        $process.Kill($true)
        [void] $process.WaitForExit(2000)
      }
    } finally {
      $process.Dispose()
    }
  }
}

function Invoke-InputCase($Case, $Bundle) {
  $collector = Join-Path $Bundle 'Collect-MozkeyTrace.ps1'
  $passive = $Case.Input -eq 'X'
  $tipSnapshot = [bool] $Case['TipSnapshot']
  $failure = $null
  $screen = [Collections.Generic.List[string]]::new()
  try {
    $output = @(& $collector -Symptom $Case.Input -NoLock -TipSnapshot:$tipSnapshot 3>&1 6>&1 | ForEach-Object {
      if ($_ -is [Management.Automation.InformationRecord]) { $screen.Add($_.MessageData) }
      elseif ($_ -is [Management.Automation.WarningRecord]) { $screen.Add($_.Message) }
      else { $_ }
    })
  } catch { $failure = $_ }

  Assert-True ([MozkeyShutdownProbe]::RawInputReleased()) 'Leaked a keyboard registration or window.'
  Assert-True ([MozkeyShutdownProbe]::Registrations() -eq 0 -and [MozkeyShutdownProbe]::UnregisterCalls() -eq 0) 'A diagnostic hotkey was registered.'
  $attempts = [MozkeyShutdownProbe]::RawRegistrationAttempts()
  $capture = & $collector -Action Status 6>$null
  $logs = Join-Path $Bundle 'logs'
  [IO.Compression.ZipFile]::ExtractToDirectory((Join-Path $capture 'diagnostics.zip'), $logs)
  $sharedEvents = @(Import-Csv -LiteralPath (Join-Path $logs 'events.csv'))
  Assert-True ($sharedEvents.Count -eq 0) 'Shared an unrelated ETW target.'
  $shown = @($screen | Where-Object { $_ -match 'vk=0x|scan=0x' })
  if ($passive -or $Case['Failure']) {
    Assert-True ($shown.Count -eq 0) 'Displayed keys without a validated packet.'
  }
  if ($Case['Failure']) {
    if ($Case.Mode -eq 7) { Assert-True (!($screen -match '左 Alt')) 'Asked for input after registration failed.' }
    Assert-True ($failure -and $failure.Exception.Message -match $Case.Failure) "Missing failure for $($Case.Failure)."
    Assert-True ($attempts -eq $Case.RegistrationCalls) "Unexpected Raw Input registration/removal calls: $attempts."
    $partial = @(Import-Csv (Join-Path $logs 'timeline.csv'))
    Assert-True (($partial.event -join ',') -eq 'baseline,before') 'Lost the pre-operation sample or reported a false result on failure.'
    Assert-True (Test-Path (Join-Path $Bundle 'etw-stop-uptime')) 'The ETW controller never received Stop.'
    Assert-True (Test-Path (Join-Path $logs 'complete.txt')) 'ETW cleanup did not complete.'
    return
  }

  if ($failure) { throw $failure }
  Assert-True ($output.Count -eq 1 -and $output[0] -eq $capture) 'Expected only the capture folder on the success stream.'
  $rows = @(Import-Csv -LiteralPath (Join-Path $logs 'timeline.csv'))
  $thread = if ($Case.Mode -eq 6) { '2' } else { '1' }
  $layout = if ($thread -eq '2') { '0x04110411' } else { '0x04090409' }
  Assert-True ($rows[0].tid -eq $thread -and $rows[0].details.Contains("layout=$layout")) 'Wrong keyboard layout for focus thread.'
  if ($passive) {
    Assert-True ($attempts -eq 0) 'The X path subscribed to keyboard input.'
    Assert-True (($rows.event -join ',') -eq 'baseline,before,tip.reply,after,tip.reply') 'Missing passive boundaries.'
    Assert-True ($rows[2].details -eq 'Acknowledged' -and $rows[4].details -eq 'NotAcknowledged') 'Wrong task window or acknowledgement.'
    return
  }

  $boundaries = $rows.event -notlike 'toggle.*'
  if ($tipSnapshot) {
    Assert-True (@($screen -match '判定不能').Count -eq 1) 'An old DLL can acknowledge both snapshots without reporting keys.'
    # The native fixture only acknowledges matching start/end requests around the input.
    $replies = @($rows | Where-Object event -eq 'tip.reply')
    Assert-True (($replies.details -join ',') -eq 'Acknowledged,Acknowledged') "Unpaired TIP requests: $($replies.details)"
    Assert-True (($boundaries -join ',') -eq 'baseline,before,tip.reply,after,tip.reply') 'Missing TIP boundaries.'
  } else {
    Assert-True (($boundaries -join ',') -eq 'baseline,before,after') 'Unexpected input boundaries.'
  }

  Assert-True (!($shown -match 'vk=0x0D')) 'Displayed Enter released before the instruction.'
  Assert-True (!($rows.details -match 'vk=0x0D')) 'Archived Enter released before the instruction.'
  # Check the complete operation. The ordinary shortcut that follows it
  # must be excluded even if both operations arrive in a single read.
  $expected = @(
    'toggle.down vk=0x5B scan=0x5B flags=0x02'
    'toggle.down vk=0x19 scan=0x1A flags=0x00'
    'toggle.down vk=0x19 scan=0x1A flags=0x00'
    'toggle.up vk=0x19 scan=0x1A flags=0x01'
    'toggle.up vk=0x5B scan=0x5B flags=0x03'
  )
  $keys = @($rows | Where-Object event -Like 'toggle.*')
  $actual = foreach ($key in $keys) {
    Assert-True ($key.source -eq 'win32' -and $key.pid -eq '12' -and $key.tid -eq $thread) 'Wrong input target.'
    Assert-True ($key.details -match ' device=1 model=VID_1234&PID_5678$') 'Missing or unstable Raw Input source.'
    "$($key.event) $($key.details -replace ' device=1 model=VID_1234&PID_5678$', '')"
  }
  Assert-True (($actual -join ',') -ceq ($expected -join ',')) "Unexpected Raw Input events: $actual"
  # The same operation must be visible live and recoverable from the default ZIP.
  Assert-True ($shown.Count -eq $keys.Count) 'Lost or extra live key events.'
  for ($i = 0; $i -lt $keys.Count; ++$i) {
    $direction = if ($keys[$i].event -eq 'toggle.down') { '押下' } else { '解放' }
    Assert-True ($shown[$i].Contains($direction) -and $shown[$i].Contains($keys[$i].details)) 'Screen and archive disagree.'
  }
  # The first press can be in a separate batch with its own clock reference.
  $times = $keys[1..4] | ForEach-Object { [DateTimeOffset]::Parse($_.utc).ToUnixTimeMilliseconds() }
  $offsets = $times | ForEach-Object { $_ - $times[0] }
  Assert-True (($offsets -join ',') -eq '0,1,2,3') "Wrong message timing in milliseconds: $offsets."
}

if ($PSCmdlet.ParameterSetName -eq 'Case') {
  $case = $cases[$Mode]
  try {
    Initialize-ShutdownProbe $Bundle
    [MozkeyShutdownProbe]::Configure($case.Mode)
    try {
      if ($case['Input']) {
        Invoke-InputCase $case $Bundle
      } else {
        Invoke-WatchCase $case $Bundle
      }
    } finally {
      [MozkeyShutdownProbe]::FinishFixture()
    }
    Write-Information -InformationAction Continue "PASS $($case.Name)"
  } catch {
    Write-Information -InformationAction Continue "FAIL $($case.Name) - $($_.Exception.Message)"
    exit 1
  }
  return
}

$root = Join-Path ([IO.Path]::GetTempPath()) ([Guid]::NewGuid().ToString('N'))
[void] [IO.Directory]::CreateDirectory($root)
$fixtures = Join-Path $PSScriptRoot 'fixtures'
. (Join-Path $fixtures 'NativeBuildFixture.ps1')
$failed = 0
try {
  $shim = Join-Path $root 'win32.so'
  & c++ -std=c++23 -shared -fPIC -pthread (Join-Path $fixtures 'Fake-MozkeyWin32.cpp') -o $shim
  if ($LASTEXITCODE -ne 0) { throw 'Could not compile the Win32 fixture.' }

  foreach ($case in $cases) {
    $caseBundle = Join-Path $root ('case-' + $case.Mode)
    $interop = Join-Path $caseBundle 'interop'
    [void] [IO.Directory]::CreateDirectory($interop)
    Copy-NativeBuildFixture $CollectorRoot $caseBundle
    Copy-Item -LiteralPath (Join-Path $CollectorRoot 'Collect-MozkeyTrace.ps1') -Destination $caseBundle
    foreach ($file in 'Mozkey472FocusSafeKeys.cs', 'Mozkey472Snapshot.cs', 'Mozkey472Toggle.cs') {
      Copy-Item -LiteralPath (Join-Path $CollectorRoot "interop/$file") -Destination $interop
    }
    foreach ($file in 'MozkeyTraceControl.exe', 'Decode-MozkeyTrace.exe') {
      $toolPath = Join-Path $caseBundle $file
      Copy-Item -LiteralPath (Join-Path $fixtures 'Fake-MozkeyTraceTools.sh') -Destination $toolPath
      & chmod +x $toolPath
      if ($LASTEXITCODE -ne 0) { throw "Could not make $file executable." }
    }
    Write-NativeBuildFixtureManifest $caseBundle
    if ((Invoke-IsolatedCase $case $caseBundle) -ne 0) { ++$failed }
  }
} finally {
  Remove-Item -LiteralPath $root -Recurse -Force
}

if ($failed) { exit 1 }
