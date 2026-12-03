[CmdletBinding()]
param(
  [Parameter(Mandatory)]
  [ValidateSet('Record', 'Guided', 'Mark', 'Snapshot', 'Stop', 'Status')]
  [string] $Action,

  [ValidateRange(1, 240)]
  [int] $Minutes = 20,

  [switch] $SnapshotsOnly,

  [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9-]{0,31}$')]
  [string] $Step = 'snapshot',

  [ValidateSet('Works', 'Fails', 'MenuOpens', 'NoMenu', 'Observed')]
  [string] $Result = 'Observed',

  [ValidatePattern('^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(?:\.\d{1,7})?(?:Z|[+-]\d{2}:\d{2})$')]
  [string] $ObservedAt,

  [ValidateRange(0, 30)]
  [int] $DelaySeconds = 5
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$captureRoot = Join-Path $PSScriptRoot 'captures'
$currentFile = Join-Path $captureRoot 'current.txt'
$controller = Join-Path $PSScriptRoot 'MozkeyTraceControl.exe'
$decoder = Join-Path $PSScriptRoot 'Decode-MozkeyTrace.exe'
$utf8 = [System.Text.UTF8Encoding]::new($false)

function Initialize-NativeQueries {
  if ('Mozkey472Snapshot' -as [type]) { return }
  Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class Mozkey472Snapshot
{
    [StructLayout(LayoutKind.Sequential)]
    public struct GuiThreadInfo
    {
        public uint Size, Flags;
        public IntPtr Active, Focus, Capture, MenuOwner, MoveSize, Caret;
        public int Left, Top, Right, Bottom;
    }

    [DllImport("user32.dll")]
    public static extern IntPtr GetForegroundWindow();

    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);

    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool GetGUIThreadInfo(uint thread, ref GuiThreadInfo info);

    [DllImport("user32.dll")]
    public static extern IntPtr GetKeyboardLayout(uint thread);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool QueryUnbiasedInterruptTime(out ulong time);
}
'@
}

function Write-TextFileAtomically($Path, $Content) {
  $pending = "$Path.tmp"
  [IO.File]::WriteAllText($pending, $Content, $utf8)
  if ([IO.File]::Exists($Path)) {
    [IO.File]::Replace($pending, $Path, [NullString]::Value)
  } else {
    [IO.File]::Move($pending, $Path)
  }
}

function Write-JsonFile($Path, $Data) {
  $serialized = $Data | ConvertTo-Json -Depth 7
  Write-TextFileAtomically $Path $serialized
}

function New-CaptureFolder($Prefix) {
  $id = [Guid]::NewGuid().ToString('N')
  $stamp = [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss')
  $path = Join-Path $captureRoot "$Prefix-$stamp-$id"
  [void][IO.Directory]::CreateDirectory($path)
  return $path
}

function Get-CurrentCapture {
  if (-not (Test-Path -LiteralPath $currentFile -PathType Leaf)) { return }
  $name = [IO.File]::ReadAllText($currentFile).Trim()
  if ($name -notmatch '^capture-\d{8}-\d{6}-[a-f0-9]{32}$') {
    throw 'Capture state contains an invalid directory name.'
  }

  $path = Join-Path $captureRoot $name
  $manifestPath = Join-Path $path 'capture.json'
  if (-not (Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
    throw 'Capture manifest is missing.'
  }
  $manifest = [IO.File]::ReadAllText($manifestPath) | ConvertFrom-Json
  if ($manifest.Session -ne ('Mozkey472-' + $name.Substring($name.Length - 32))) {
    throw 'Capture manifest has a mismatched trace session name.'
  }
  return [pscustomobject]@{ Path = $path; Manifest = $manifest }
}

function Get-ActiveTime {
  [uint64] $ticks = 0
  if (-not [Mozkey472Snapshot]::QueryUnbiasedInterruptTime([ref] $ticks)) {
    throw 'Could not read the active system clock.'
  }
  return $ticks
}

function Get-ForegroundSnapshot($WaitSeconds) {
  Initialize-NativeQueries
  if ($WaitSeconds -gt 0) {
    Write-Host "Return to the test input field. Snapshot in $WaitSeconds seconds."
    Start-Sleep -Seconds $WaitSeconds
  }

  $capturedAt = [DateTimeOffset]::UtcNow
  $window = [Mozkey472Snapshot]::GetForegroundWindow()
  [uint32] $processId = 0
  $threadId = [Mozkey472Snapshot]::GetWindowThreadProcessId($window, [ref] $processId)
  $gui = [Mozkey472Snapshot+GuiThreadInfo]::new()
  $gui.Size = [Runtime.InteropServices.Marshal]::SizeOf($gui)
  $guiRead = $threadId -ne 0 -and [Mozkey472Snapshot]::GetGUIThreadInfo($threadId, [ref] $gui)
  $guiError = $null
  if ($threadId -ne 0 -and -not $guiRead) {
    $guiError = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
  }

  $layout = $null
  if ($threadId -ne 0) {
    $handle = [Mozkey472Snapshot]::GetKeyboardLayout($threadId)
    if ($handle -ne [IntPtr]::Zero) { $layout = '0x{0:X8}' -f ($handle.ToInt64() -band 0xFFFFFFFFL) }
  }
  $focusThread = $null
  if ($guiRead -and $gui.Focus -ne [IntPtr]::Zero) {
    [uint32] $focusProcess = 0
    $focusThread = [Mozkey472Snapshot]::GetWindowThreadProcessId($gui.Focus, [ref] $focusProcess)
  }
  $stableForeground = $window -ne [IntPtr]::Zero -and
    $window -eq [Mozkey472Snapshot]::GetForegroundWindow()

  $appName = $null
  $mozkeyTipLoaded = $null
  $target = if ($processId -ne 0) { Get-Process -Id $processId -ErrorAction SilentlyContinue }
  if ($target) {
    $appName = $target.ProcessName
    try {
      $modules = $target.Modules
      if ($null -ne $modules) {
        $mozkeyTipLoaded = @($modules | Where-Object { $_.ModuleName -match '^mozc_tip.*\.dll$' }).Count -gt 0
      }
    } catch { }
  }

  $session = (Get-Process -Id $PID).SessionId
  $inputServices = @(
    Get-Process -Name ctfmon,TextInputHost,mozc_server -ErrorAction SilentlyContinue |
      Where-Object SessionId -eq $session |
      Select-Object ProcessName, Id, StartTime
  )
  $powerLog = 'Read'
  $powerEvents = @()
  try {
    $powerEvents = @(
      Get-WinEvent -FilterHashtable @{
        LogName = 'System'
        ProviderName = 'Microsoft-Windows-Kernel-Power'
        Id = 42, 107, 506, 507
        StartTime = (Get-Date).AddHours(-2)
      } -MaxEvents 30 | Select-Object TimeCreated, Id
    )
  } catch {
    if ($_.FullyQualifiedErrorId -notlike 'NoMatchingEventsFound*') {
      $powerLog = 'Unavailable'
    }
  }

  $focusPresent = $null
  $caretPresent = $null
  if ($guiRead) {
    $focusPresent = $gui.Focus -ne [IntPtr]::Zero
    $caretPresent = $gui.Caret -ne [IntPtr]::Zero
  }

  return [ordered]@{
    SnapshotUtc = $capturedAt.ToString('o')
    ForegroundStableDuringRead = $stableForeground
    ForegroundApplication = $appName
    ForegroundProcessId = $processId
    ForegroundThreadId = $threadId
    KeyboardLayout = $layout
    GuiFocusQuerySucceeded = $guiRead
    GuiFocusQueryError = $guiError
    FocusPresent = $focusPresent
    CaretPresent = $caretPresent
    FocusThreadId = $focusThread
    MozkeyTipLoaded = $mozkeyTipLoaded
    InputServices = $inputServices
    PowerLogStatus = $powerLog
    PowerEvents = $powerEvents
  }
}

function Write-CaptureObservation($Path, $Label, $Outcome, $WaitSeconds, [switch] $ResultOnly) {
  $markedAt = [DateTimeOffset]::UtcNow
  $operationUtc = $null
  if ($ObservedAt) {
    $operationUtc = [DateTimeOffset]::Parse($ObservedAt, [Globalization.CultureInfo]::InvariantCulture).ToUniversalTime().ToString('o')
  }
  $heading = if ($Action -in @('Mark', 'Guided')) { 'marks' } else { 'snapshot' }
  $snapshotStatus = if ($ResultOnly) { 'NotRequested' } else { 'Pending' }
  $fileName = '{0}-{1}-{2}-{3}.json' -f $heading, $markedAt.ToString('yyyyMMdd-HHmmssfff'),
    $Label, [Guid]::NewGuid().ToString('N').Substring(0, 8)
  $file = Join-Path $Path $fileName
  $observation = [ordered]@{
    MarkerUtc = $markedAt.ToString('o')
    OperationUtc = $operationUtc
    SnapshotUtc = $null
    SnapshotStatus = $snapshotStatus
    Step = $Label
    OperatorResult = $Outcome
  }
  Write-JsonFile $file $observation
  if ($ResultOnly) {
    Write-Output $file
    return
  }

  try {
    $snapshot = Get-ForegroundSnapshot $WaitSeconds
  } catch {
    $observation.SnapshotStatus = 'Unavailable'
    Write-JsonFile $file $observation
    Write-Warning "Foreground snapshot failed. The operator observation is saved in $file."
    Write-Output $file
    return
  }
  foreach ($entry in $snapshot.GetEnumerator()) {
    $observation[$entry.Key] = $entry.Value
  }
  $observation.SnapshotStatus = 'Captured'
  Write-JsonFile $file $observation
  Write-Output $file
}

function Export-Trace($Path) {
  $raw = Join-Path $Path 'events.etl'
  if (-not (Test-Path -LiteralPath $raw -PathType Leaf)) { return }
  if (-not (Test-Path -LiteralPath $decoder -PathType Leaf)) {
    Write-Warning 'Decode-MozkeyTrace.exe is missing. Raw events.etl is available.'
    return
  }

  $csvPath = Join-Path $Path 'events.csv'
  $pending = "$csvPath.tmp"
  $reportPath = Join-Path $Path 'decoder.txt'
  try {
    # Use an OS process so stderr does not become PowerShell terminating errors.
    $process = Start-Process -FilePath $decoder -ArgumentList ('"{0}"' -f $raw) -WindowStyle Hidden `
      -RedirectStandardOutput $pending -RedirectStandardError $reportPath -PassThru -Wait
    if ($process.ExitCode -ne 0) {
      Write-Warning "ETL decoding failed (exit $($process.ExitCode)). Raw events.etl was kept. See $reportPath."
      return
    }
    Move-Item -LiteralPath $pending -Destination $csvPath -Force
    Write-Output $csvPath
  } finally {
    Remove-Item -LiteralPath $pending -ErrorAction SilentlyContinue
  }
}

function Stop-Trace($Capture) {
  $log = Join-Path $Capture.Path 'etw-stop.txt'
  if ([IO.File]::Exists($log) -and [IO.File]::ReadAllLines($log) -contains 'control_status=0') {
    return
  }
  if (-not (Test-Path -LiteralPath $controller -PathType Leaf)) {
    throw 'Restore MozkeyTraceControl.exe and run Stop to finalize the ETW capture.'
  }
  $stopOutput = & $controller stop $Capture.Manifest.Session
  $stopCode = $LASTEXITCODE
  $stopOutput | Set-Content -LiteralPath $log -Encoding ASCII
  # ERROR_MORE_DATA and ERROR_WMI_INSTANCE_NOT_FOUND both leave the session stopped.
  if ($stopCode -eq 234 -or $stopCode -eq 4201) {
    if (Test-Path -LiteralPath (Join-Path $Capture.Path 'events.etl') -PathType Leaf) {
      Write-Warning "ETW session has ended, but final session counters are unavailable (status $stopCode). See decoder.txt after export."
    }
  } elseif ($stopCode -ne 0) {
    throw "Could not stop ETW for this capture (status $stopCode). Run Stop as the original operator with appropriate privileges."
  }
}

function Get-CaptureLock {
  $lockFile = Join-Path $captureRoot 'record.lock'
  try { return [IO.File]::Open($lockFile, 'OpenOrCreate', 'Write', 'None') }
  catch [IO.IOException] { return $null }
}

function Complete-Capture($Capture) {
  $etw = Join-Path $Capture.Path 'etw-start.txt'
  $startLog = if ([IO.File]::Exists($etw)) { [IO.File]::ReadAllLines($etw) }
  $startFailed = $startLog -match '^start_status=[1-9][0-9]*$'
  $attempted = Test-Path -LiteralPath (Join-Path $Capture.Path 'etw-starting.txt') -PathType Leaf
  if (($attempted -or $startLog -contains 'start_status=0') -and -not $startFailed) {
    Stop-Trace $Capture
  }

  try { Export-Trace $Capture.Path }
  catch { Write-Warning ('ETL conversion failed. Raw events.etl was kept. ' + $_.Exception.Message) }
  [IO.File]::WriteAllText((Join-Path $Capture.Path 'complete.txt'), [DateTimeOffset]::UtcNow.ToString('o'), $utf8)
}

function Test-RecordingActive($Deadline, $StopRequest) {
  return (Get-ActiveTime) -lt $Deadline -and
    -not (Test-Path -LiteralPath $StopRequest -PathType Leaf)
}

function Read-GuidedKey($Prompt, [string[]] $Choices, $Deadline, $StopRequest) {
  Write-Host $Prompt
  while (Test-RecordingActive $Deadline $StopRequest) {
    if ([Console]::KeyAvailable) {
      $key = [Console]::ReadKey($true).KeyChar.ToString().ToLowerInvariant()
      if ($key -in $Choices) { return $key }
    } else {
      Start-Sleep -Milliseconds 100
    }
  }
}

function Wait-GuidedSnapshot($Deadline, $StopRequest, $Seconds) {
  if ($Seconds -gt 0) {
    Write-Host "Return to the target text field for the snapshot in $Seconds seconds."
    $snapshotAt = (Get-ActiveTime) + [uint64] [TimeSpan]::FromSeconds($Seconds).Ticks
    while ((Get-ActiveTime) -lt $snapshotAt -and (Test-RecordingActive $Deadline $StopRequest)) {
      Start-Sleep -Milliseconds 100
    }
  }
  return Test-RecordingActive $Deadline $StopRequest
}

function Invoke-GuidedRecording($Capture, $Deadline, $StopRequest) {
  $phases = @{ b = 'baseline'; s = 'stuck'; n = 'notepad' }
  $operations = [ordered]@{
    alt = 'Did left Alt+backtick switch the input mode?'
    left = 'Did left-clicking the IME icon switch the input mode?'
    right = 'Did right-clicking the IME icon open its menu?'
  }
  while (Test-RecordingActive $Deadline $StopRequest) {
    Write-Host 'In the target field, try left Alt+backtick, left click, and right click before returning here.'
    $choice = Read-GuidedKey 'Record results for [B] Before lock  [S] Same field after unlock  [N] New Notepad  [Q] Finish' `
      @('b', 's', 'n', 'q') $Deadline $StopRequest
    if (-not $choice -or $choice -eq 'q') { return }
    $phase = $phases[$choice]

    foreach ($operation in $operations.Keys) {
      $prompt = "$($operations[$operation]) [Y] Yes  [N] No  [U] Untested  [Q] Finish"
      $answer = Read-GuidedKey $prompt @('y', 'n', 'u', 'q') $Deadline $StopRequest
      if (-not $answer -or $answer -eq 'q') { return }
      if ($answer -eq 'u') { continue }
      $outcome = if ($operation -eq 'right') {
        if ($answer -eq 'y') { 'MenuOpens' } else { 'NoMenu' }
      } else {
        if ($answer -eq 'y') { 'Works' } else { 'Fails' }
      }
      Write-CaptureObservation $Capture.Path "$phase-$operation" $outcome 0 -ResultOnly
    }

    if (-not (Wait-GuidedSnapshot $Deadline $StopRequest $DelaySeconds)) { return }
    Write-CaptureObservation $Capture.Path "$phase-after" 'Observed' 0
  }
}

function Start-Recording([switch] $Guided) {
  Initialize-NativeQueries
  $lock = Get-CaptureLock
  if ($null -eq $lock) { throw 'Another recording is already active. Use Status or Stop.' }
  try {
    $previous = Get-CurrentCapture
    if ($previous -and -not (Test-Path -LiteralPath (Join-Path $previous.Path 'complete.txt'))) {
      Complete-Capture $previous
    }

    $path = New-CaptureFolder 'capture'
    $name = Split-Path -Leaf $path
    $manifest = [ordered]@{
      Session = 'Mozkey472-' + $name.Substring($name.Length - 32)
      RecordingStartUtc = [DateTimeOffset]::UtcNow.ToString('o')
      ActiveMinutes = $Minutes
      WindowsSessionId = (Get-Process -Id $PID).SessionId
      SnapshotsOnlyRequested = [bool] $SnapshotsOnly
    }
    Write-JsonFile (Join-Path $path 'capture.json') $manifest
    Write-TextFileAtomically $currentFile $name
    $capture = [pscustomobject]@{ Path = $path; Manifest = $manifest }
    Write-Host "Capture folder $path"

    try {
      if ($SnapshotsOnly) {
        Write-Host 'Snapshots-only mode.'
      } elseif (-not (Test-Path -LiteralPath $controller -PathType Leaf)) {
        Write-Warning 'MozkeyTraceControl.exe is missing. Continuing with snapshots only.'
      } else {
        [IO.File]::WriteAllText((Join-Path $path 'etw-starting.txt'), $manifest.Session, $utf8)
        $startOutput = & $controller start $manifest.Session (Join-Path $path 'events.etl')
        $startCode = $LASTEXITCODE
        $startOutput | Set-Content -LiteralPath (Join-Path $path 'etw-start.txt') -Encoding ASCII
        if ($startCode -ne 0) {
          Write-Warning "ETW start failed (status $startCode). See etw-start.txt. Operator observations are still available."
        } else {
          $unconfirmed = @('mozkey_enable', 'windows_tsf_enable', 'windows_tsf_ui_enable' |
            Where-Object { $startOutput -notcontains "$_=0" })
          if ($unconfirmed.Count -gt 0) {
            Write-Warning "ETW provider enable incomplete ($($unconfirmed -join ', ')). See etw-start.txt. Keeping available events."
          } else {
            Write-Host 'ETW provider configuration accepted. Verify a normal operation produces the expected events.'
          }
        }
      }

      $deadline = (Get-ActiveTime) + [uint64] [TimeSpan]::FromMinutes($Minutes).Ticks
      $request = Join-Path $path 'stop.request'
      if ($Guided) {
        Invoke-GuidedRecording $capture $deadline $request
      } else {
        while (Test-RecordingActive $deadline $request) {
          Start-Sleep -Milliseconds 750
        }
      }
    } finally {
      Complete-Capture $capture
    }
    Write-Output $path
  } finally {
    $lock.Dispose()
  }
}

[void][IO.Directory]::CreateDirectory($captureRoot)
switch ($Action) {
  'Record' { Start-Recording }
  'Guided' {
    if ([Console]::IsInputRedirected) { throw 'Guided needs an interactive terminal. Use Record for unattended capture.' }
    if ($ObservedAt) { throw 'Use Mark with ObservedAt to supply an exact operation time.' }
    Start-Recording -Guided
  }
  'Snapshot' {
    Write-CaptureObservation (New-CaptureFolder 'snapshot') $Step $Result $DelaySeconds
  }
  'Mark' {
    $capture = Get-CurrentCapture
    if (-not $capture -or (Test-Path -LiteralPath (Join-Path $capture.Path 'complete.txt'))) {
      throw 'There is no active recording to mark. Use Record or Snapshot.'
    }
    Write-CaptureObservation $capture.Path $Step $Result $DelaySeconds
  }
  'Stop' {
    $lock = Get-CaptureLock
    try {
      $capture = Get-CurrentCapture
      if (-not $capture) { throw 'There is no recording to stop.' }
      if (-not (Test-Path -LiteralPath (Join-Path $capture.Path 'complete.txt'))) {
        if ($null -eq $lock) {
          [IO.File]::WriteAllText((Join-Path $capture.Path 'stop.request'), [DateTimeOffset]::UtcNow.ToString('o'), $utf8)
          Write-Host 'Stop requested. The Record terminal will finish exporting the trace.'
        } else {
          Complete-Capture $capture
        }
      }
    } finally {
      if ($null -ne $lock) { $lock.Dispose() }
    }
    Write-Output $capture.Path
  }
  'Status' {
    $capture = Get-CurrentCapture
    if (-not $capture) { Write-Output 'No recording has been started.'; break }
    if (Test-Path -LiteralPath (Join-Path $capture.Path 'complete.txt')) {
      Write-Host 'Recording stopped.'
    } else {
      Write-Host 'Recording is active or requires Stop after an interrupted controller.'
    }
    Write-Output $capture.Path
  }
}
