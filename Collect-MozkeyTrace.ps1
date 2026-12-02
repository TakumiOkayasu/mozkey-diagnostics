[CmdletBinding()]
param(
  [Parameter(Mandatory)]
  [ValidateSet('Record', 'Mark', 'Snapshot', 'Stop', 'Status')]
  [string] $Action,

  [ValidateRange(1, 240)]
  [int] $Minutes = 20,

  [switch] $SnapshotsOnly,

  [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9-]{0,31}$')]
  [string] $Step = 'snapshot',

  [ValidateSet('Works', 'Fails', 'MenuOpens', 'NoMenu', 'Observed')]
  [string] $Result = 'Observed',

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

function Write-JsonFile($Path, $Data) {
  $serialized = $Data | ConvertTo-Json -Depth 7
  [IO.File]::WriteAllText($Path, $serialized, $utf8)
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

function Write-ForegroundSnapshot($Path, $Label, $Outcome, $WaitSeconds) {
  $markedAt = [DateTimeOffset]::UtcNow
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
  $guiError = if ($threadId -ne 0 -and -not $guiRead) {
    [Runtime.InteropServices.Marshal]::GetLastWin32Error()
  }

  $layout = if ($threadId -ne 0) {
    $handle = [Mozkey472Snapshot]::GetKeyboardLayout($threadId)
    if ($handle -ne [IntPtr]::Zero) { '0x{0:X8}' -f ($handle.ToInt64() -band 0xFFFFFFFFL) }
  }
  $focusThread = if ($guiRead -and $gui.Focus -ne [IntPtr]::Zero) {
    [uint32] $focusProcess = 0
    [Mozkey472Snapshot]::GetWindowThreadProcessId($gui.Focus, [ref] $focusProcess)
  }
  $stableForeground = $window -eq [Mozkey472Snapshot]::GetForegroundWindow()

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

  $heading = if ($Action -eq 'Mark') { 'marks' } else { 'snapshot' }
  $fileName = '{0}-{1}-{2}-{3}.json' -f $heading, $markedAt.ToString('yyyyMMdd-HHmmssfff'),
    $Label, [Guid]::NewGuid().ToString('N').Substring(0, 8)
  $file = Join-Path $Path $fileName
  Write-JsonFile $file ([ordered]@{
    MarkerUtc = $markedAt.ToString('o')
    SnapshotUtc = $capturedAt.ToString('o')
    Step = $Label
    OperatorResult = $Outcome
    ForegroundStableDuringRead = $stableForeground
    ForegroundApplication = $appName
    ForegroundProcessId = $processId
    ForegroundThreadId = $threadId
    KeyboardLayout = $layout
    GuiFocusQuerySucceeded = $guiRead
    GuiFocusQueryError = $guiError
    FocusThreadId = $focusThread
    MozkeyTipLoaded = $mozkeyTipLoaded
    InputServices = $inputServices
    PowerLogStatus = $powerLog
    PowerEvents = $powerEvents
  })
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
  $reportPath = Join-Path $Path 'decoder.txt'
  # Use an OS process so stderr does not become PowerShell terminating errors.
  $process = Start-Process -FilePath $decoder -ArgumentList ('"{0}"' -f $raw) -WindowStyle Hidden `
    -RedirectStandardOutput $csvPath -RedirectStandardError $reportPath -PassThru -Wait
  if ($process.ExitCode -ne 0) {
    Write-Warning "ETL decoding failed. See $reportPath."
  } else {
    Write-Output $csvPath
  }
}

function Stop-Trace($Capture) {
  $stopOutput = & $controller stop $Capture.Manifest.Session
  $stopCode = $LASTEXITCODE
  $stopOutput | Set-Content -LiteralPath (Join-Path $Capture.Path 'etw-stop.txt') -Encoding ASCII
  # ERROR_WMI_INSTANCE_NOT_FOUND means the session was already stopped.
  if ($stopCode -ne 0 -and $stopCode -ne 4201) {
    Write-Warning "Could not stop ETW for this capture (status $stopCode). Run Stop as the original operator with appropriate privileges."
    return $false
  }
  return $true
}

function Get-CaptureLock {
  $lockFile = Join-Path $captureRoot 'record.lock'
  try { return [IO.File]::Open($lockFile, 'OpenOrCreate', 'Write', 'None') }
  catch [IO.IOException] { return $null }
}

function Complete-Capture($Capture) {
  $etw = Join-Path $Capture.Path 'etw-start.txt'
  $started = $false
  if (Test-Path -LiteralPath $etw -PathType Leaf) {
    $started = [IO.File]::ReadAllLines($etw) -contains 'start_status=0'
  } elseif ((Test-Path -LiteralPath (Join-Path $Capture.Path 'etw-starting.txt')) -and
            (Test-Path -LiteralPath $controller -PathType Leaf)) {
    & $controller query $Capture.Manifest.Session | Out-Null
    if ($LASTEXITCODE -eq 0) {
      $started = $true
    } elseif ($LASTEXITCODE -ne 4201) {
      Write-Warning 'Could not determine whether the interrupted ETW session is still running. Run Stop with appropriate ETW rights.'
      return
    }
  }

  if ($started -and -not (Stop-Trace $Capture)) { return }
  if ($started) {
    try { Export-Trace $Capture.Path }
    catch { Write-Warning ('ETL conversion failed. Raw events.etl was kept. ' + $_.Exception.Message) }
  }
  [IO.File]::WriteAllText((Join-Path $Capture.Path 'complete.txt'), [DateTimeOffset]::UtcNow.ToString('o'), $utf8)
}

function Start-Recording {
  Initialize-NativeQueries
  $lock = Get-CaptureLock
  if ($null -eq $lock) { throw 'Another recording is already active. Use Status or Stop.' }
  try {
    $previous = Get-CurrentCapture
    if ($previous -and -not (Test-Path -LiteralPath (Join-Path $previous.Path 'complete.txt'))) {
      Complete-Capture $previous
      if (-not (Test-Path -LiteralPath (Join-Path $previous.Path 'complete.txt'))) {
        throw 'The preceding ETW session still needs to be stopped.'
      }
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
    [IO.File]::WriteAllText($currentFile, $name, $utf8)
    $capture = [pscustomobject]@{ Path = $path; Manifest = $manifest }
    Write-Host "Capture folder $path"

    try {
      if ($SnapshotsOnly) {
        Write-Host 'Snapshots-only mode. Use Mark to record an observation.'
      } elseif (-not (Test-Path -LiteralPath $controller -PathType Leaf)) {
        Write-Warning 'MozkeyTraceControl.exe is missing. Continuing with snapshots only.'
      } else {
        [IO.File]::WriteAllText((Join-Path $path 'etw-starting.txt'), $manifest.Session, $utf8)
        $startOutput = & $controller start $manifest.Session (Join-Path $path 'events.etl')
        $startCode = $LASTEXITCODE
        $startOutput | Set-Content -LiteralPath (Join-Path $path 'etw-start.txt') -Encoding ASCII
        if ($startCode -eq 0) {
          Write-Host 'ETW started. Individual provider status is in etw-start.txt.'
        } else {
          Write-Warning "ETW unavailable (status $startCode). Continuing with snapshots only. Start PowerShell with ETW rights to enable tracing."
        }
      }

      $startedAt = Get-ActiveTime
      $maxTicks = [uint64] [TimeSpan]::FromMinutes($Minutes).Ticks
      $request = Join-Path $path 'stop.request'
      while (((Get-ActiveTime) - $startedAt) -lt $maxTicks -and
             -not (Test-Path -LiteralPath $request -PathType Leaf)) {
        Start-Sleep -Milliseconds 750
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
  'Snapshot' {
    Write-ForegroundSnapshot (New-CaptureFolder 'snapshot') $Step $Result $DelaySeconds
  }
  'Mark' {
    $capture = Get-CurrentCapture
    if (-not $capture -or (Test-Path -LiteralPath (Join-Path $capture.Path 'complete.txt'))) {
      throw 'There is no active recording to mark. Use Record or Snapshot.'
    }
    Write-ForegroundSnapshot $capture.Path $Step $Result $DelaySeconds
  }
  'Stop' {
    $capture = Get-CurrentCapture
    if (-not $capture) { throw 'There is no recording to stop.' }
    $lock = Get-CaptureLock
    if ($null -eq $lock) {
      [IO.File]::WriteAllText((Join-Path $capture.Path 'stop.request'), [DateTimeOffset]::UtcNow.ToString('o'), $utf8)
      Write-Host 'Stop requested. The Record terminal will finish exporting the trace.'
    } else {
      try {
        if (-not (Test-Path -LiteralPath (Join-Path $capture.Path 'complete.txt'))) {
          Complete-Capture $capture
        }
      } finally {
        $lock.Dispose()
      }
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
