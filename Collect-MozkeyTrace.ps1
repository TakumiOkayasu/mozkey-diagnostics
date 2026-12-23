#Requires -Version 7.0

[CmdletBinding()]
param(
  [ValidateSet('Diagnose', 'Record', 'Watch', 'WatchImeX', 'Guided', 'Mark', 'Snapshot', 'Stop', 'Status', 'Compare')]
  [string] $Action = 'Diagnose',

  [ValidateRange(1, 240)]
  [int] $Minutes = 20,

  [string] $AnalyzeZip,
  [string] $FailureZip,
  [string] $RecoveryZip,

  [switch] $SnapshotsOnly,

  [switch] $RequireEtw,

  [switch] $FocusSafe,
  [switch] $TipSnapshot,

  [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9-]{0,31}$')]
  [string] $Step = 'snapshot',

  [ValidateSet('Works', 'Fails', 'MenuOpens', 'NoMenu', 'Observed')]
  [string] $Result = 'Observed',

  [ValidatePattern('^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(?:\.\d{1,7})?(?:Z|[+-]\d{2}:\d{2})$')]
  [string] $ObservedAt,

  [ValidateRange(0, 30)]
  [int] $DelaySeconds = 5,

  [ValidateSet('A', 'X')]
  [string] $Symptom,
  [string] $TargetProcess,
  [switch] $NoLock,
  [ValidateSet('External', 'Internal', 'Unknown')]
  [string] $Keyboard = 'Unknown',
  [ValidateSet('US','JIS','Unknown')]
  [string] $HardwareLayout = 'Unknown',
  [switch] $KeepFiles,
  [switch] $Encrypt,
  [string] $ProtectZip
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$InformationPreference = 'Continue'
if ($PSScriptRoot) {
  $root = $PSScriptRoot
  $controller = Join-Path $root 'MozkeyTraceControl.exe'
  $decoder = Join-Path $root 'Decode-MozkeyTrace.exe'
  $nativeBuildScript = Join-Path $root 'Build-NativeHelpers.ps1'
  $interopRoot = Join-Path $root 'interop'
} else {
  # The standalone entry point supplies the executable and its in-memory resources.
  $root = Split-Path -LiteralPath $binary
  $controller = $decoder = $binary
  $nativeBuildScript = $interopRoot = $null
}
$captureRoot = Join-Path $root 'captures'
$currentFile = Join-Path $captureRoot 'current.txt'
$utf8 = [System.Text.UTF8Encoding]::new($false)

function Import-InteropType($Name) {
  if ($Name -as [type]) { return }
  if ($interopRoot) {
    Add-Type -LiteralPath (Join-Path $interopRoot "$Name.cs")
  } else {
    Add-Type -TypeDefinition $package.$Name
  }
}

function Initialize-SnapshotQuery {
  Import-InteropType 'Mozkey472Snapshot'
}

function Register-CaptureHotkeyListener([int[]] $Numbers = @(8, 9, 10, 11)) {
  Import-InteropType 'Mozkey472FocusSafeKeys'
  return [Mozkey472FocusSafeKeys]::new($Numbers)
}

function Publish-TextFile($Pending, $Path) {
  if ([IO.File]::Exists($Path)) {
    [IO.File]::Replace($Pending, $Path, [NullString]::Value)
  } else {
    [IO.File]::Move($Pending, $Path)
  }
}

function Write-TextFileAtomically($Path, $Content) {
  $pending = "$Path.$([IO.Path]::GetRandomFileName())"
  # ReplaceFile keeps both names on removal (1175), sharing (32) or lock (33) failures.
  $retryable = 0x80070497, 0x80070020, 0x80070021
  try {
    [IO.File]::WriteAllText($pending, $Content, $utf8)
    for ($attempt = 1; ; $attempt++) {
      try {
        Publish-TextFile $pending $Path
        return
      } catch [IO.IOException] {
        if ($attempt -ge 4 -or $_.Exception.GetBaseException().HResult -notin $retryable) { throw }
        Start-Sleep -Milliseconds (50 * $attempt)
      }
    }
  } catch {
    $hr = $_.Exception.GetBaseException().HResult
    $file = [IO.Path]::GetFileName($Path)
    Write-Warning ('保存に失敗しました。対象 {0} / HRESULT 0x{1:X8}' -f $file, $hr) -WarningAction Continue
    # On 1176/1177 the pending file may be the only recoverable copy.
    if ($hr -notin 0x80070498, 0x80070499) {
      Remove-Item -LiteralPath $pending -Force -ErrorAction SilentlyContinue
    }
    throw
  }
}

function Write-JsonFile($Path, $Data) {
  $serialized = $Data | ConvertTo-Json -Depth 7
  Write-TextFileAtomically $Path $serialized
}

function Initialize-CaptureFolder($Prefix, $Id = [Guid]::NewGuid().ToString('N')) {
  $stamp = [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss')
  $path = Join-Path $captureRoot "$Prefix-$stamp-$id"
  [void][IO.Directory]::CreateDirectory($path)
  return $path
}

function Get-CurrentCapture {
  if (-not (Test-Path -LiteralPath $currentFile -PathType Leaf)) { return }
  $name = [IO.File]::ReadAllText($currentFile).Trim()
  if ($name -notmatch '^(?<done>done:)?(?<folder>capture-\d{8}-\d{6}-(?<id>[a-f0-9]{32}))$') {
    throw 'captures\current.txt に書かれた保存先フォルダーの名前が正しくありません。'
  }

  $path = Join-Path $captureRoot $Matches.folder
  # A completed bundle can be moved independently of the recording state.
  if ($Matches.ContainsKey('done')) {
    if (![IO.Directory]::Exists($path)) { return }
    return [pscustomobject]@{ Path = $path; Manifest = $null }
  }
  if (![IO.File]::Exists((Join-Path $path 'capture.json')) -and [IO.File]::Exists((Join-Path $path 'diagnostics.zip'))) {
    return [pscustomobject]@{ Path = $path; Manifest = $null }
  }
  $manifestPath = Join-Path $path 'capture.json'
  if (-not (Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
    throw '保存先に capture.json が見つかりません。'
  }
  $manifest = [IO.File]::ReadAllText($manifestPath) | ConvertFrom-Json
  if ($manifest.Session -ne ('Mozkey472-' + $Matches.id)) {
    throw 'capture.json の ETW セッション名が保存先フォルダーの名前と一致しません。'
  }
  return [pscustomobject]@{ Path = $path; Manifest = [pscustomobject]$manifest }
}

function ConvertTo-TraceTimestamp([string] $Timestamp) {
  return [DateTimeOffset]::Parse($Timestamp, [Globalization.CultureInfo]::InvariantCulture)
}

# Only stable observations authorize ETW rows in a shared archive.
function Get-SharedFiles($Files, $Stage, $Trial) {
  $targets = @{}
  $trialTarget = if ($Trial) { "$($Trial.ProcessId),$($Trial.ThreadId)" }
  foreach ($file in $Files) {
    if ($file.Name -eq 'win32.csv') {
      $first = Import-Csv -LiteralPath $file.FullName | Select-Object -First 1
      if ($first -and $first.event -eq 'baseline' -and $first.details -match '(^| )stable=True( |$)' -and $first.pid -match '^[1-9]\d*$' -and $first.tid -match '^[1-9]\d*$') {
        $key = "$($first.pid),$($first.tid)"
        if (!$Trial -or $key -eq $trialTarget) { $targets[$key] = $true }
      }
    }
    if ($file.Extension -ne '.json') { continue }
    $data = [IO.File]::ReadAllText($file.FullName)
    $mark = $data | ConvertFrom-Json -AsHashtable
    if (!$Trial -and $file.Name -like 'marks-*' -and $mark['ForegroundStableDuringRead'] -is [bool] -and $mark['ForegroundStableDuringRead'] -and
        $mark['ForegroundProcessId'] -match '^[1-9]\d*$' -and $mark['FocusThreadId'] -match '^[1-9]\d*$') {
      $targets["$($mark['ForegroundProcessId']),$($mark['FocusThreadId'])"] = $true
    }
    # Preserve offsets and timestamp precision even on older PowerShell versions.
    $document = [Text.Json.JsonDocument]::Parse($data)
    try {
      $fields = foreach ($property in $document.RootElement.EnumerateObject()) {
        if ($property.Name -notin 'ForegroundApplication','InputServices','PowerEvents','PowerLogStatus','WindowsSessionId','TargetProcess') {
          $property.ToString()
        }
      }
      [IO.File]::WriteAllText((Join-Path $Stage $file.Name), ('{' + ($fields -join ',') + '}'), $utf8)
    } finally { $document.Dispose() }
  }
  foreach ($file in $Files) {
    $trialEvents = $Trial -and $file.Name -eq 'events.csv'
    if ($trialEvents -and !$targets.Count) { continue }
    $out = Join-Path $Stage $file.Name
    if ($file.Extension -eq '.csv') {
      # Both writers produce a fixed first four columns, with optional CSV quotes.
      $reader = [IO.File]::OpenText($file.FullName)
      try {
        $header = $reader.ReadLine()
        if (!$header -or !$header.Replace('"','').StartsWith('utc,pid,tid,source,')) { throw 'Unexpected CSV columns.' }
        $writer = [IO.StreamWriter]::new($out, $false, $utf8)
        try {
          $writer.WriteLine($header)
          while ($null -ne ($row = $reader.ReadLine())) {
            $parts = $row.Split(',', 5)
            if ($parts.Length -ne 5) { throw 'Incomplete diagnostic row.' }
            $key = $parts[1].Trim('"') + ',' + $parts[2].Trim('"')
            if ($trialEvents) {
              # A trace can span several trials on the exact same PID/TID.
              if (!$targets.ContainsKey($key) -or $parts[3].Trim('"') -cnotin 'mozkey','windows-tsf-msctf','windows-tsf-ui') { continue }
              $utc = ConvertTo-TraceTimestamp ($parts[0].Trim('"'))
              if ($utc -ge $Trial.StartUtc -and $utc -lt $Trial.EndUtc) { $writer.WriteLine($row) }
            } elseif ($targets.ContainsKey($key)) { $writer.WriteLine($row) }
            elseif ($parts[3].Trim('"') -eq 'win32') {
              $writer.WriteLine("$($parts[0]),,,win32,$($parts[4])")
            }
          }
        } finally { $writer.Dispose() }
      } finally { $reader.Dispose() }
    }
    if ([IO.File]::Exists($out)) { Get-Item -LiteralPath $out } else { $file }
  }
}

function Get-ActiveTime {
  [uint64] $ticks = 0
  if (-not [Mozkey472Snapshot]::QueryUnbiasedInterruptTime([ref] $ticks)) {
    throw 'Windows の稼働時間を取得できませんでした。'
  }
  return $ticks
}

function Get-InputState([switch] $Immediate) {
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

  $focusThread = $null
  [uint32] $focusProcess = 0
  if ($guiRead -and $gui.Focus -ne [IntPtr]::Zero) {
    $focusThread = [Mozkey472Snapshot]::GetWindowThreadProcessId($gui.Focus, [ref] $focusProcess)
  }
  $layout = $null
  if ($focusThread) {
    $handle = [Mozkey472Snapshot]::GetKeyboardLayout($focusThread)
    if ($handle -ne [IntPtr]::Zero) { $layout = '0x{0:X8}' -f ($handle.ToInt64() -band 0xFFFFFFFFL) }
  }
  $stableForeground = $window -ne [IntPtr]::Zero -and
    $window -eq [Mozkey472Snapshot]::GetForegroundWindow()
  $taskbar = $false
  $secureFocus = $false
  if ($Immediate -and $stableForeground) {
    $taskbar = [Mozkey472Snapshot]::IsTaskbarWindow($window)
    if ($guiRead) {
      $secureFocus = [Mozkey472Snapshot]::IsPasswordEdit($gui.Focus)
      $verified = [Mozkey472Snapshot+GuiThreadInfo]::new()
      $verified.Size = $gui.Size
      $stableForeground = [Mozkey472Snapshot]::GetGUIThreadInfo($threadId, [ref] $verified) -and
        $verified.Focus -eq $gui.Focus -and $window -eq [Mozkey472Snapshot]::GetForegroundWindow()
    }
  }
  $state = [ordered]@{
    Window = $window
    FocusWindow = $gui.Focus
    FocusProcessId = $focusProcess
    ForegroundStableDuringRead = $stableForeground
    ForegroundProcessId = $processId
    ForegroundThreadId = $threadId
    KeyboardLayout = $layout
    GuiFocusQuerySucceeded = $guiRead
    GuiFocusQueryError = $guiError
    FocusPresent = if ($guiRead) { $gui.Focus -ne [IntPtr]::Zero }
    CaretPresent = if ($guiRead) { $gui.Caret -ne [IntPtr]::Zero }
    FocusThreadId = $focusThread
    GuiMenuActive = if ($guiRead) { $gui.IsMenuActive }
    GuiMenuOwnerPresent = if ($guiRead) { $gui.MenuOwner -ne [IntPtr]::Zero }
  }
  if ($Immediate) {
    $state['IsTaskbar'] = $taskbar
    $state['SecureFocus'] = $secureFocus
  }
  return $state
}

function Get-ForegroundSnapshot($WaitSeconds, [switch] $TipSnapshot) {
  Initialize-SnapshotQuery
  if ($WaitSeconds -gt 0) {
    Write-Information "対象の入力欄に戻ってください。$WaitSeconds 秒後に入力欄の状態を記録します。"
    Start-Sleep -Seconds $WaitSeconds
  }

  $capturedAt = [DateTimeOffset]::UtcNow
  $snapshot = Get-InputState
  $processId = $snapshot.ForegroundProcessId
  $tipSnapshotStatus = $null
  $tipSnapshotUtc = $null
  if ($TipSnapshot) {
    if (-not $snapshot.ForegroundStableDuringRead) {
      $tipSnapshotStatus = 'ForegroundChanged'
    } elseif (-not $snapshot.FocusThreadId -or $snapshot.FocusProcessId -ne $processId) {
      $tipSnapshotStatus = 'FocusUnavailable'
    } else {
      $tipSnapshotUtc = [DateTimeOffset]::UtcNow.ToString('o')
      $tipSnapshotStatus = [Mozkey472Snapshot]::RequestTipSnapshot($snapshot.Window, $processId, $snapshot.FocusThreadId)
    }
  }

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
    } catch {
      Write-Verbose '対象アプリの Mozkey DLL の読み込み状態を確認できませんでした。'
    }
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

  foreach ($key in 'Window', 'FocusWindow', 'FocusProcessId') { $snapshot.Remove($key) }
  $snapshot['SnapshotUtc'] = $capturedAt.ToString('o')
  $snapshot['ForegroundApplication'] = $appName
  $snapshot['MozkeyTipLoaded'] = $mozkeyTipLoaded
  $snapshot['InputServices'] = $inputServices
  $snapshot['PowerLogStatus'] = $powerLog
  $snapshot['PowerEvents'] = $powerEvents
  if ($TipSnapshot) {
    $snapshot['TipSnapshotStatus'] = $tipSnapshotStatus
    $snapshot['TipSnapshotUtc'] = $tipSnapshotUtc
  }
  return $snapshot
}

function Format-JstTimestamp([DateTimeOffset] $Timestamp) {
  return $Timestamp.ToOffset([TimeSpan]::FromHours(9)).ToString('o')
}

function Write-CaptureObservation($Path, $Label, $Outcome, $WaitSeconds, [switch] $ResultOnly,
    [DateTimeOffset] $MarkerUtc = [DateTimeOffset]::UtcNow, [switch] $Standalone, [string] $ObservedAt,
    [switch] $TipSnapshot) {
  $operationTime = if ($ObservedAt) {
    [DateTimeOffset]::Parse($ObservedAt, [Globalization.CultureInfo]::InvariantCulture)
  }
  $heading = if ($Standalone) { 'snapshot' } else { 'marks' }
  $snapshotStatus = if ($ResultOnly) { 'NotRequested' } else { 'Pending' }
  $fileName = '{0}-{1}-{2}-{3}.json' -f $heading, $MarkerUtc.ToString('yyyyMMdd-HHmmssfff'),
    $Label, [Guid]::NewGuid().ToString('N').Substring(0, 8)
  $file = Join-Path $Path $fileName
  $observation = [ordered]@{
    MarkerUtc = $MarkerUtc.ToString('o')
    MarkerJst = Format-JstTimestamp $MarkerUtc
    OperationUtc = if ($null -ne $operationTime) { $operationTime.ToUniversalTime().ToString('o') }
    OperationJst = if ($null -ne $operationTime) { Format-JstTimestamp $operationTime }
    SnapshotUtc = $null
    SnapshotJst = $null
    SnapshotStatus = $snapshotStatus
    Step = $Label
    OperatorResult = $Outcome
  }
  if ($TipSnapshot) { $observation['TipSnapshotStatus'] = 'Unavailable' }
  Write-JsonFile $file $observation

  if (-not $ResultOnly) {
    $snapshot = try { Get-ForegroundSnapshot $WaitSeconds -TipSnapshot:$TipSnapshot } catch { $null }
    $warning = $null
    if ($null -eq $snapshot) {
      $observation.SnapshotStatus = 'Unavailable'
      $warning = "入力欄の状態を確認できませんでした。操作結果は $file に保存しました。"
    } else {
      foreach ($entry in $snapshot.GetEnumerator()) {
        $observation[$entry.Key] = $entry.Value
      }
      if ($observation.SnapshotUtc) {
        $snapshotTime = [DateTimeOffset]::Parse($observation.SnapshotUtc, [Globalization.CultureInfo]::InvariantCulture)
        $observation.SnapshotJst = Format-JstTimestamp $snapshotTime
      }
      $observation.SnapshotStatus = 'Captured'
      if ($snapshot['GuiFocusQuerySucceeded'] -eq $false -or $snapshot['ForegroundStableDuringRead'] -eq $false) {
        $warning = "入力先のウィンドウを確認できませんでした。操作結果と取れた情報は $file に保存しました。"
      }
    }
    Write-JsonFile $file $observation
    if ($warning) { Write-Warning $warning }
    if ($TipSnapshot) {
      if ($observation['TipSnapshotStatus'] -eq 'Acknowledged') {
        Write-Information '診断 DLL が応答しました。'
      } else {
        Write-Warning "Mozkey の内部状態を採取できませんでした ($($observation['TipSnapshotStatus']))。"
      }
    }
  }
  Write-Output $file
}

function Write-TraceCsvWithJst($Source, $Destination) {
  $reader = [IO.File]::OpenText($Source)
  try {
    $header = $reader.ReadLine()
    if (-not $header -or -not $header.StartsWith('utc,', [StringComparison]::Ordinal)) {
      throw 'ETL の変換結果に utc 列がありません。'
    }
    $writer = [IO.StreamWriter]::new($Destination, $false, $utf8)
    try {
      $writer.WriteLine("$header,jst")
      while ($null -ne ($line = $reader.ReadLine())) {
        $comma = $line.IndexOf(',')
        if ($comma -le 0) { throw 'ETL の変換結果に時刻がありません。' }
        $eventTime = [DateTimeOffset]::ParseExact($line.Substring(0, $comma), "yyyy-MM-dd'T'HH:mm:ss.fff'Z'",
          [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]::AssumeUniversal)
        $writer.WriteLine("$line,$(Format-JstTimestamp $eventTime)")
      }
    } finally {
      $writer.Dispose()
    }
  } finally {
    $reader.Dispose()
  }
}

function Export-Trace($Path) {
  $raw = Join-Path $Path 'events.etl'
  if (-not (Test-Path -LiteralPath $raw -PathType Leaf)) { return }
  if (-not (Test-Path -LiteralPath $decoder -PathType Leaf)) {
    Write-Warning 'Decode-MozkeyTrace.exe が見つかりません。変換前の events.etl は残っています。'
    return
  }

  $decodeArgs = '"{0}"' -f $raw
  if ($nativeBuildScript) {
    & $nativeBuildScript -VerifyOnly -Name Decode-MozkeyTrace
  } else {
    $decodeArgs = "--decode $decodeArgs"
  }

  $csvPath = Join-Path $Path 'events.csv'
  $decoded = "$csvPath.decoded.tmp"
  $pending = "$csvPath.tmp"
  $reportPath = Join-Path $Path 'decoder.txt'
  try {
    # Use an OS process so stderr does not become PowerShell terminating errors.
    $process = Start-Process -FilePath $decoder -ArgumentList $decodeArgs -WindowStyle Hidden `
      -RedirectStandardOutput $decoded -RedirectStandardError $reportPath -PassThru -Wait
    if ($process.ExitCode -ne 0) {
      Write-Warning "ETL を変換できませんでした（終了コード $($process.ExitCode)）。events.etl は残っています。decoder.txt を確認してください。"
      return
    }
    Write-TraceCsvWithJst $decoded $pending
    Move-Item -LiteralPath $pending -Destination $csvPath -Force
    Write-Output $csvPath
  } finally {
    Remove-Item -LiteralPath $decoded, $pending -ErrorAction SilentlyContinue
  }
}

function Read-EtwStatus($Output, [string] $Name) {
  $prefix = "$Name="
  $fields = @((-split ($Output -join ' ')) | Where-Object { $_.StartsWith($prefix, [StringComparison]::Ordinal) })
  $value = [uint32] 0
  if ($fields.Count -eq 1 -and [uint32]::TryParse($fields[0].Substring($prefix.Length),
      [Globalization.NumberStyles]::None, [Globalization.CultureInfo]::InvariantCulture, [ref] $value)) {
    return $value
  }
}

function Open-EtwSession($Capture) {
  if (-not (Test-Path -LiteralPath $controller -PathType Leaf)) {
    throw 'ETW の開始に必要な MozkeyTraceControl.exe が見つかりません。'
  }

  if ($nativeBuildScript) {
    & $nativeBuildScript -VerifyOnly -Name MozkeyTraceControl, Decode-MozkeyTrace
  }

  $path = $Capture.Path
  $session = $Capture.Manifest.Session
  [IO.File]::WriteAllText((Join-Path $path 'etw-starting.txt'), $session, $utf8)
  $startOutput = & $controller start $session (Join-Path $path 'events.etl')
  $startCode = $LASTEXITCODE
  $startOutput | Set-Content -LiteralPath (Join-Path $path 'etw-start.txt') -Encoding ASCII
  $unconfirmed = foreach ($name in 'start_status', 'mozkey_enable', 'windows_tsf_enable', 'windows_tsf_ui_enable') {
    $status = Read-EtwStatus $startOutput $name
    if ($null -eq $status) { "$name=不明" }
    elseif ($status -ne 0) { "$name=$status" }
  }
  if ($startCode -ne 0 -or $unconfirmed) {
    $message = "ETW を開始できませんでした (コード $startCode)。$($unconfirmed -join ', ')。etw-start.txt を確認してください。"
    $startStatus = Read-EtwStatus $startOutput 'start_status'
    if ($startStatus -eq 183 -or ($null -eq $startStatus -and $startCode -eq 183)) {
      $message += ' セッション名が競合しました。実行中の記録を確認してからやり直してください。'
    } elseif ($startStatus -eq 5 -or $startCode -eq 5) {
      $message += ' 管理者として開いた PowerShell でやり直してください。'
    }
    throw $message
  }
  Write-Information 'ETW を開始しました。'
}

function Write-EtwLossWarning($StopOutput) {
  $events = Read-EtwStatus $StopOutput 'events_lost'
  $buffers = Read-EtwStatus $StopOutput 'log_buffers_lost'
  if ($null -eq $events -or $null -eq $buffers) {
    Write-Warning 'ETW は停止しました。終了時の欠落件数を確認できなかったため、記録は不完全です。'
  } elseif ($events -ne 0 -or $buffers -ne 0) {
    Write-Warning "ETW の記録は不完全です (events_lost=$events, log_buffers_lost=$buffers)。"
  }
}

function Close-EtwSession($Capture) {
  $log = Join-Path $Capture.Path 'etw-stop.txt'
  if ([IO.File]::Exists($log)) {
    $previous = [IO.File]::ReadAllLines($log)
    if ((Read-EtwStatus $previous 'control_status') -in 0, 234, 4201) {
      Write-EtwLossWarning $previous
      return
    }
  }
  if (-not (Test-Path -LiteralPath $controller -PathType Leaf)) {
    throw 'MozkeyTraceControl.exe を元のフォルダーに戻し、-Action Stop で記録を止めてください。'
  }
  $stopOutput = & $controller stop $Capture.Manifest.Session
  $stopCode = $LASTEXITCODE
  $stopOutput | Set-Content -LiteralPath $log -Encoding ASCII
  # ERROR_MORE_DATA and ERROR_WMI_INSTANCE_NOT_FOUND both leave the session stopped.
  $stopStatus = Read-EtwStatus $stopOutput 'control_status'
  if ($stopCode -notin 234, 4201 -and ($stopCode -ne 0 -or $stopStatus -ne 0)) {
    throw "ETW を停止できませんでした（状態コード $stopCode）。記録を始めたユーザーで管理者 PowerShell を開き、-Action Stop を実行してください。"
  }
  Write-EtwLossWarning $stopOutput
}

function Read-ReportEntry($Archive, $Name, $Limit) {
  $entries = @($Archive.Entries | Where-Object FullName -eq $Name)
  if ($entries.Count -ne 1 -or $entries[0].Length -gt $Limit) { throw "Invalid $Name" }
  $reader = [IO.StreamReader]::new($entries[0].Open())
  try {
    $buffer = [char[]]::new(8192)
    $text = [Text.StringBuilder]::new()
    while (($count = $reader.Read($buffer, 0, $buffer.Length)) -gt 0) {
      if ($text.Length + $count -gt $Limit) { throw "Invalid $Name" }
      [void]$text.Append($buffer, 0, $count)
    }
    return $text.ToString()
  } finally { $reader.Dispose() }
}

# Follow the resident writer's 1-based evidence references, including the CSV header.
function Read-ResidentMarkers($Path) {
  if ([IO.FileInfo]::new($Path).Length -gt 64MB) { throw 'Archive too large' }
  $archive = [IO.Compression.ZipFile]::OpenRead($Path)
  try {
    $report = Read-ReportEntry $archive 'report.json' 2MB | ConvertFrom-Json -Depth 8
    $lines = (Read-ReportEntry $archive 'timeline.csv' 32MB) -split '\r?\n'
    if ($report.schema -ne 1 -or $report.markers -ne $report.evidence.Count -or
        $lines[0] -cne 'utc,pid,tid,source,event_id,event,details') { throw 'Invalid report' }
    $unknownLoss = $report.PSObject.Properties['traceLossKnown'] -and -not $report.traceLossKnown
    $loss = $unknownLoss -or $report.historyTruncated -or $report.rejected -or $report.eventsLost -or $report.buffersLost
    $previous = 1
    foreach ($item in $report.evidence) {
      $line = [int]$item.markerLine
      if ($line -le $previous -or $line -gt $lines.Count) { throw 'Invalid marker reference' }
      $fields = $lines[$line - 1].Split(',')
      if ($fields.Count -ne 7 -or $fields[3] -cne 'resident' -or $fields[5] -cne 'marker') { throw 'Invalid marker' }
      $counts = @{}
      foreach ($name in 'raw','keyboard','openChange','profile','service') {
        if ($item.$name -isnot [array]) { throw 'Invalid evidence' }
        $last = $previous
        foreach ($index in $item.$name) {
          if ($index -isnot [long] -or $index -le $last -or $index -ge $line) { throw 'Invalid evidence reference' }
          $origin = $lines[$index - 1].Split(',')
          if ($origin[1] -ne $fields[1] -or $origin[2] -ne $fields[2]) { throw 'Unrelated evidence' }
          $valid = switch ($name) {
            'raw' { $origin[3] -eq 'resident' -and $origin[5] -eq 'toggle.down' }
            'keyboard' { $origin[3] -eq 'mozkey' -and $origin[5] -like 'tip.keyboard.*' -and $origin[5] -ne 'tip.keyboard.observation' }
            'openChange' { $origin[3] -eq 'mozkey' -and $origin[5] -eq 'tip.mode.open_change' }
            'profile' { $origin[3] -eq 'windows-tsf-msctf' -and $origin[5] -like 'input_profile.*' }
            'service' { $origin[3] -eq 'windows-tsf-msctf' -and $origin[6] -eq 'service=MozcCompatible' }
          }
          if (!$valid) { throw 'Invalid evidence category' }
          $last = $index
        }
        $counts[$name] = $item.$name.Count
      }
      $previous = $line
      if ($fields[1] -notmatch '^[1-9]\d*$' -or $fields[2] -notmatch '^[1-9]\d*$' -or
          $fields[6] -cnotmatch '^hkl=(0x[0-9A-F]{8}) focus=true provider=(registered|notObserved|unknown) hklVsOpposite=(changed|same|unknown) result=(stuck|works|ime-x)$') { continue }
      [pscustomobject]@{
        Time = [DateTimeOffset]::Parse($fields[0]); Target = "$($fields[1])/$($fields[2])"
        Layout = $Matches[1]; Provider = $Matches[2]; Result = $Matches[4]; Line = $line
        Counts = $counts; Loss = $loss
      }
    }
  } finally { $archive.Dispose() }
}

function Compare-ResidentReports($Failure, $Recovery) {
  try {
    $Failure = (Get-Item -LiteralPath $Failure -ErrorAction Stop).FullName
    $Recovery = (Get-Item -LiteralPath $Recovery -ErrorAction Stop).FullName
    $markers = @(Read-ResidentMarkers $Failure)
    $before = $markers | Where-Object Result -in 'stuck','ime-x' | Select-Object -Last 1
    if ($Failure -cne $Recovery) { $markers = @(Read-ResidentMarkers $Recovery) }
    $after = $markers | Where-Object {
      $before -and $_.Result -eq 'works' -and $_.Target -eq $before.Target -and $_.Time -gt $before.Time
    } | Select-Object -First 1
  } catch { throw '常駐診断の ZIP を読み取れません。report.json と timeline.csv を確認してください。' }
  if (!$after) { throw '同じ PID・TID で障害の後に復旧した記録がありません。' }
  "障害 ($($before.Result)) → 復旧 (works) / timeline.csv $($before.Line) → $($after.Line) 行目"
  if ($before.Loss -or $after.Loss) { '欠落あり。記録件数だけでは判断できません。' }
  "HKL  $($before.Layout) → $($after.Layout)"
  "provider  $($before.Provider) → $($after.Provider)"
  foreach ($name in $before.Counts.Keys | Sort-Object) {
    "$name  $($before.Counts[$name]) → $($after.Counts[$name])"
  }
}

function Get-CaptureLock {
  $lockFile = Join-Path $captureRoot 'record.lock'
  try { return [IO.File]::Open($lockFile, 'OpenOrCreate', 'Write', 'None') }
  catch [IO.IOException] { return $null }
}

# HRESULT failures are not evidence of an absent document, context or private context.
function Test-FocusSnapshot([string] $Details, [switch] $RequireContext) {
  $fields = @{}
  foreach ($token in $Details.Split(' ')) {
    if ($token -cnotmatch '^(hr|top_hr|document|context|managed)=([0-9]+)$') { return $false }
    $key = $Matches[1]
    $value = 0
    if ($fields.ContainsKey($key) -or -not [int]::TryParse($Matches[2], [ref] $value)) { return $false }
    $fields[$key] = $value
  }
  if ($fields.Count -ne 5) { return $false }
  if ($RequireContext -and ($fields.hr -ne 0 -or $fields.top_hr -ne 0 -or !$fields.context)) { return $false }
  return $fields.document -le 1 -and
    $fields.context -le $fields.document -and $fields.managed -le $fields.context
}

function Write-KeyObservation($Details) {
  if ($Details -eq 'tested=0 down=0 preserved=0 toggle=1' -or
      $Details -cnotmatch '^tested=([01]) down=([01]) preserved=([01]) toggle=([01])$') {
    Write-Information 'Mozkey のキー通知は判定不能です。診断 DLL の版と操作前後の記録を確認してください。'
    return
  }
  $paths = @(
    if ($Matches[1] -eq '1') { '事前判定' }
    if ($Matches[2] -eq '1') { '押下処理' }
    if ($Matches[3] -eq '1') { '予約キー' }
  )
  if (!$paths.Count) {
    Write-Information '操作前後の問い合わせの間に、Mozkey で修飾キーを除く押下・予約キーの通知なし。Raw Input の記録と照合してください。'
    return
  }
  $route = $paths -join '・'
  if ($route -eq '事前判定') { $route += 'のみ' }
  $toggle = if ($Matches[4] -eq '1') { '切り替え候補あり' } else { '切り替え候補なし' }
  Write-Information "Mozkey のキー通知 (操作前後の問い合わせ間)  $route ($toggle)"
}

function Export-InputTimeline($Path, [switch] $ObserveKeys, [switch] $CheckTip, [switch] $SkipEvents, [switch] $Structured) {
  $samples = @(Import-Csv -LiteralPath (Join-Path $Path 'win32.csv'))
  $timeColumn = 'utc'
  if ($Structured) {
    # Compare instants while preserving the timestamp text in the exported CSV.
    $timeColumn = 'TimelineInstant'
    foreach ($sample in $samples) {
      $sample | Add-Member -Name $timeColumn -Value (ConvertTo-TraceTimestamp $sample.utc) -MemberType NoteProperty
    }
  }
  $target = $samples[0]
  $events = Join-Path $Path 'events.csv'
  $contextThreads = @{}
  if ($target.event -eq 'baseline' -and $samples[-1].event -eq 'target.unavailable') {
    foreach ($sample in $samples) {
      if ($sample.event -in 'target.retry','target.unavailable' -and $sample.pid -match '^[1-9][0-9]*$' -and
          $sample.tid -match '^[1-9][0-9]*$') {
        $contextThreads["$($sample.pid)/$($sample.tid)"] = $true
      }
    }
  }
  # Keep recovery context separate from the original thread's TIP replies.
  $context = [Collections.Generic.List[object]]::new()
  $matching = if (!$SkipEvents -and [IO.File]::Exists($events)) {
    Import-Csv -LiteralPath $events | ForEach-Object {
      if ($Structured) {
        $_ | Add-Member -Name $timeColumn -Value (ConvertTo-TraceTimestamp $_.utc) -MemberType NoteProperty
      }
      if ($_.PSObject.Properties['pid'] -and $_.PSObject.Properties['tid'] -and
          $_.$timeColumn -ge $target.$timeColumn -and $_.$timeColumn -le $samples[-1].$timeColumn) {
        if ($_.pid -eq $target.pid -and $_.tid -eq $target.tid) {
          $_
        } elseif ($contextThreads.ContainsKey("$($_.pid)/$($_.tid)") -and $_.source -in 'windows-tsf-msctf','windows-tsf-ui') {
          $_.details = "scope=context $($_.details)".TrimEnd()
          $context.Add($_)
        }
      }
    }
  }
  @($samples; $matching; $context) | Sort-Object $timeColumn -Stable | Select-Object utc, pid, tid, source, event, details |
    Export-Csv -LiteralPath (Join-Path $Path 'timeline.csv') -Encoding utf8
  $validPhases = @()
  $builds = @()
  $hasContext = $true
  $previousSnapshot = $null
  $observation = $null
  for ($i = 1; $i -lt $samples.Count; $i++) {
    $reply = $samples[$i]
    if ($reply.event -ne 'tip.reply' -or $reply.details -ne 'Acknowledged') { continue }
    $start = $samples[$i - 1]
    if ($target.pid -notmatch '^[1-9][0-9]*$' -or $target.tid -notmatch '^[1-9][0-9]*$' -or
        $start.pid -ne $target.pid -or $start.tid -ne $target.tid -or
        $reply.pid -ne $target.pid -or $reply.tid -ne $target.tid) { continue }
    $responses = @($matching | Where-Object {
      $_ -and $_.source -eq 'mozkey' -and $_.$timeColumn -ge $start.$timeColumn -and $_.$timeColumn -le $reply.$timeColumn
    })
    $snapshots = @($responses | Where-Object event -eq 'tip.focus.snapshot')
    if ($snapshots.Count -ne 1) {
      if (!$Structured) { Write-Warning "$($start.event) に対応する tip.focus.snapshot を特定できません。内部状態の比較はできません。" }
    } elseif (-not (Test-FocusSnapshot $snapshots[0].details)) {
      if (!$Structured) { Write-Warning "$($start.event) の内部状態を比較できません。timeline.csv で tip.focus.snapshot の取得結果を確認してください。" }
    } elseif (!$previousSnapshot -or $previousSnapshot.$timeColumn -lt $snapshots[0].$timeColumn) {
      $previousSnapshot = $snapshots[0]
      $validPhases += $start.event
      if ($CheckTip -and !(Test-FocusSnapshot $previousSnapshot.details -RequireContext)) { $hasContext = $false }
      $build = @($responses | Where-Object event -eq 'tip.diagnostic.build')
      if ($build.Count -eq 1) { $builds += $build[0] }
      if ($ObserveKeys -and $start.event -eq 'after') {
        $summaries = @($responses | Where-Object event -eq 'tip.keyboard.observation')
        if ($summaries.Count -eq 1) { $observation = $summaries[0].details }
      }
    }
  }
  $paired = ($validPhases -join ',') -eq 'before,after' -and @($samples | Where-Object event -eq 'tip.reply').Count -eq 2
  if ($Structured) {
    $replies = @($samples | Where-Object event -eq 'tip.reply' | ForEach-Object details)
    if ($paired -and $hasContext) { return 'Paired' }
    if ($paired) { return 'ContextUnconfirmed' }
    if (!$replies.Count) { return 'NotRequested' }
    if ($replies -contains 'Acknowledged') {
      if ($SkipEvents) { return 'TraceUnavailable' }
      return 'Unmatched'
    }
    if ($replies -cne 'TaskWindowUnavailable') { return 'NoReply' }
    return 'Unavailable'
  }
  if ($CheckTip) {
    if (!$paired) { Write-Information '診断 TIP の稼働は未確認です。操作前後の応答と ETW 記録を照合できません。' }
    elseif ($hasContext) { Write-Information '診断 TIP の応答と入力欄を確認しました。' }
    else { Write-Information '診断 TIP の応答あり。入力欄は未確認です。' }
    if ($paired -and $builds.Count -eq 2 -and $builds[0].utc -lt $builds[1].utc -and
        $builds[0].details -ceq $builds[1].details) {
      $buildDetails = $builds[0].details
    } else { $buildDetails = '' }
    switch -CaseSensitive ($buildDetails) {
      'version=10400 recovery=0' { Write-Information '診断版  従来版 (recovery=0)' }
      'version=10400 recovery=1' { Write-Information '診断版  #545 適用版 (recovery=1)' }
      default { Write-Information '診断版は未確認です。操作前後で同じ版の応答を確認できません。' }
    }
  }
  if ($ObserveKeys) {
    if (!$paired) { $observation = $null }
    Write-KeyObservation $observation
  }
}

function Test-CaptureComplete($Capture) {
  return $null -eq $Capture.Manifest -or [IO.File]::Exists((Join-Path $Capture.Path 'complete.txt'))
}

# The packaged dependency is pinned at build time and loaded only for opt-in exports.
function Import-ArchiveLibrary {
  $bytes = [Convert]::FromBase64String($package.ArchiveLibrary)
  $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes))
  if ($hash -ne '32ea2d0ce3512e74f1c7ad82591fe67e6b8939d76a8a4ff9c93ead030131e71c') {
    throw 'Invalid embedded archive library.'
  }
  if (!('ICSharpCode.SharpZipLib.Zip.ZipFile' -as [type])) { [void][Reflection.Assembly]::Load($bytes) }
}

function Get-ArchivePassword {
  $first = Read-Host 'ZIP のパスワード (12 文字以上)' -AsSecureString
  try {
    if (!$first -or $first.Length -lt 12) { throw 'ZIP のパスワードが短すぎます。' }
    $second = Read-Host '確認のため再入力' -AsSecureString
    try {
      # The ZIP library requires a string. Convert only for this export.
      $value = [Net.NetworkCredential]::new('', $first).Password
      if (![string]::Equals($value, [Net.NetworkCredential]::new('', $second).Password, [StringComparison]::Ordinal)) {
        throw 'ZIP のパスワードが一致しません。'
      }
      return $value
    } finally { if ($second) { $second.Dispose() } }
  } finally { if ($first) { $first.Dispose() } }
}

function Get-CaptureZipEntryName($File, [string] $Stage) {
  if (!$Stage) { return $File.Name }
  return [IO.Path]::GetRelativePath($Stage, $File.FullName).Replace('\', '/')
}

function Write-EncryptedZip($Files, $Temporary, [string] $Stage, [scriptblock] $ReadPassword = { Get-ArchivePassword }) {
  $password = & $ReadPassword
  if ($password -isnot [string] -or $password.Length -lt 12) { throw 'ZIP の暗号化を中止しました。' }
  Import-ArchiveLibrary
  $output = [IO.File]::Open($Temporary, 'CreateNew')
  try {
    $writer = [ICSharpCode.SharpZipLib.Zip.ZipOutputStream]::new($output)
    try {
      $writer.Password = $password
      foreach ($file in $Files) {
        $entry = [ICSharpCode.SharpZipLib.Zip.ZipEntry]::new((Get-CaptureZipEntryName $file $Stage))
        $entry.AESKeySize = 256
        $writer.PutNextEntry($entry)
        $inputFile = $file.OpenRead()
        try { $inputFile.CopyTo($writer) } finally { $inputFile.Dispose() }
        $writer.CloseEntry()
      }
      $writer.Finish()
    } finally { $writer.Dispose() }
  } finally { $output.Dispose() }

  $zip = [ICSharpCode.SharpZipLib.Zip.ZipFile]::new($Temporary)
  try {
    $zip.Password = $password
    if ($zip.Count -ne $Files.Count) { throw 'Incomplete encrypted archive.' }
    foreach ($file in $Files) {
      $entry = $zip.GetEntry((Get-CaptureZipEntryName $file $Stage))
      if (!$entry -or $entry.AESKeySize -ne 256) { throw 'Missing encrypted entry.' }
      $stream = $zip.GetInputStream($entry)
      try { $hash = (Get-FileHash -InputStream $stream).Hash } finally { $stream.Dispose() }
      if ($hash -ne (Get-FileHash -LiteralPath $file.FullName).Hash) { throw 'Archive verification failed.' }
    }
  } finally { $zip.Close() }
}

function Write-CaptureZip($Files, $Temporary, [string] $Stage, [switch] $Encrypt, [scriptblock] $ReadPassword = { Get-ArchivePassword }) {
  if ($Encrypt) {
    Write-EncryptedZip $Files $Temporary $Stage $ReadPassword
    return
  }
  $archive = [IO.Compression.ZipFile]::Open($Temporary, 'Create')
  try {
    foreach ($file in $Files) {
      $name = Get-CaptureZipEntryName $file $Stage
      [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $file.FullName, $name)
    }
  } finally { $archive.Dispose() }
  $check = [IO.Compression.ZipFile]::OpenRead($Temporary)
  try {
    foreach ($file in $Files) {
      $name = Get-CaptureZipEntryName $file $Stage
      $stream = $check.GetEntry($name).Open()
      try { $hash = (Get-FileHash -InputStream $stream).Hash } finally { $stream.Dispose() }
      if ($hash -ne (Get-FileHash -LiteralPath $file.FullName).Hash) { throw "Changed: $name" }
    }
  } finally { $check.Dispose() }
}

function Protect-DiagnosticZip([string] $Path) {
  $source = Get-Item -LiteralPath $Path -ErrorAction Stop
  if ($source.PSIsContainer -or $source.LinkType -or $source.Name -ne 'diagnostics.zip') {
    throw '指定できるのは diagnostics.zip だけです。'
  }
  $target = Join-Path $source.DirectoryName 'diagnostics.encrypted.zip'
  if (Test-Path -LiteralPath $target) { throw '暗号化した ZIP が既にあります。' }
  $temp = Join-Path $source.DirectoryName ([IO.Path]::GetRandomFileName())
  try {
    Write-EncryptedZip @($source) $temp
    [IO.File]::Move($temp, $target)
    return $target
  } finally { [IO.File]::Delete($temp) }
}

function Compress-Capture($Path, [string] $Snapshot, [switch] $Encrypt) {
  if ($Snapshot) {
    $files = @(Get-Item -LiteralPath $Snapshot)
    if ($files[0].LinkType -or $files[0].DirectoryName -ne $Path) { throw 'Invalid snapshot source.' }
    $required = @($files[0].Name)
  } else {
    $required = @('capture.json','complete.txt')
    # Only include files produced by this collector. Never include raw ETW payloads.
    $files = @(Get-ChildItem -LiteralPath $Path -File | Where-Object {
      -not $_.LinkType -and $_.Name -match '^(capture\.json|marks-\d{8}-\d{9}-[a-z0-9][a-z0-9-]{0,31}-[a-f0-9]{8}\.json|(timeline|win32|events)\.csv|(complete|decoder|etw-starting|etw-start|etw-stop)\.txt|stop\.request)$'
    })
  }
  $zip = Join-Path $Path 'diagnostics.zip'
  $originals = $files
  $stage = New-Item -ItemType Directory -Path (Join-Path $Path ([IO.Path]::GetRandomFileName()))
  try {
    $files = @(Get-SharedFiles $originals $stage.FullName)
  } catch {
    Remove-Item -LiteralPath $stage.FullName -Recurse -Force
    throw
  }
  $temp = Join-Path $Path ([IO.Path]::GetRandomFileName())
  try {
    foreach ($name in $required) {
      if ($name -notin $files.Name) { throw "Missing $name" }
    }
    Write-CaptureZip $files $temp -Encrypt:$Encrypt
    if ($Snapshot) {
      [IO.File]::Move($temp, $zip)
      [IO.File]::Delete($Snapshot)
      return $zip
    }
    # Publish only after the raw trace has a separate, non-overwriting destination.
    $raw = Join-Path $Path 'events.etl'
    if (Test-Path -LiteralPath $raw) {
      $private = Join-Path $captureRoot 'private'
      $destination = Join-Path $private (Split-Path $Path -Leaf)
      [void][IO.Directory]::CreateDirectory($private)
      if ((Get-Item -LiteralPath $private -Force).LinkType -or (Get-Item -LiteralPath $raw -Force).LinkType) {
        throw 'Refusing a linked trace or private directory.'
      }
      $null = New-Item -Path $destination -ItemType Directory -ErrorAction Stop
      [IO.File]::Move($raw, (Join-Path $destination 'events.etl'))
    }
    [IO.File]::Move($temp, $zip)
    Write-TextFileAtomically $currentFile ('done:' + (Split-Path -Leaf $Path))
    # Keep the completion marker until the manifest has been removed.
    foreach ($file in $originals | Sort-Object { $_.Name -eq 'complete.txt' }) { $file.Delete() }
  } finally {
    [IO.File]::Delete($temp)
    Remove-Item -LiteralPath $stage.FullName -Recurse -Force
  }
}

function Complete-Capture($Capture) {
  $etw = Join-Path $Capture.Path 'etw-start.txt'
  $startLog = if ([IO.File]::Exists($etw)) { [IO.File]::ReadAllLines($etw) }
  # A nonzero StartTrace status, including a collision, never grants ownership.
  $startFailed = $startLog -match '^start_status=[1-9][0-9]*$'
  $alreadyStopped = (Read-EtwStatus $startLog 'stop_status') -in 0, 234, 4201
  $attempted = Test-Path -LiteralPath (Join-Path $Capture.Path 'etw-starting.txt') -PathType Leaf
  $hasTrace = [IO.File]::Exists((Join-Path $Capture.Path 'events.etl'))
  if (($startLog -contains 'start_status=0' -or ($attempted -and $hasTrace)) -and !$startFailed -and !$alreadyStopped) {
    Close-EtwSession $Capture
  }

  $decoded = $null
  try { $decoded = Export-Trace $Capture.Path }
  catch { Write-Warning "ETL を変換できませんでした。events.etl は残っています。`n$($_.Exception.Message)" }
  if ([IO.File]::Exists((Join-Path $Capture.Path 'win32.csv'))) {
    try {
      $manifest = $Capture.Manifest
      $checkTip = $manifest.PSObject.Properties['TipSnapshotRequested'] -and $manifest.TipSnapshotRequested
      $observe = $checkTip -and $manifest.PSObject.Properties['Symptom'] -and $manifest.Symptom -eq 'A'
      Export-InputTimeline $Capture.Path -ObserveKeys:$observe -CheckTip:$checkTip -SkipEvents:(!$decoded)
    } catch {
      Write-Warning "timeline.csv を作成できませんでした。win32.csv と ETW の記録を確認してください。`n$($_.Exception.Message)"
    }
  }
  [IO.File]::WriteAllText((Join-Path $Capture.Path 'complete.txt'), [DateTimeOffset]::UtcNow.ToString('o'), $utf8)
  Save-CaptureBundle $Capture
}

function Test-BundleRequested($Manifest) {
  return $Manifest -and $Manifest.PSObject.Properties['Bundle'] -and $Manifest.Bundle
}

function Save-CaptureBundle($Capture) {
  if (!(Test-BundleRequested $Capture.Manifest)) { return }
  $encrypt = $Capture.Manifest.PSObject.Properties['Encrypt'] -and $Capture.Manifest.Encrypt
  try { Compress-Capture $Capture.Path -Encrypt:$encrypt }
  catch {
    Write-Warning '記録は停止しました。ZIP がない場合は次の記録を始める前に -Action Stop で再保存してください。ZIP がある場合は記録先と private を確認してください。' -WarningAction Continue
    throw
  }
}

function Get-TrialMetadata([Collections.IDictionary] $Trial) {
  $operation = $Trial['Operation']
  $answers = switch -CaseSensitive ($operation) {
    'Toggle' { 'A','Hiragana','X','Other' }
    'ObserveX' { 'Appeared','Absent' }
    'ClickLeft' { 'Switched','NoChange' }
    'Hover' { 'Shown','NotShown' }
    'ClickRight' { 'Opened','NotOpened' }
  }
  $status = $Trial['Status']
  $answer = $Trial['Answer']
  if (!$answer) { $answer = if ($status -ceq 'NotAttempted') { 'NotAttempted' } else { 'Unknown' } }
  if (!$answers -or $Trial['Id'] -notmatch '^[1-9][0-9]{0,3}$' -or $Trial['Locked'] -isnot [bool] -or
    $status -cnotin 'Recorded','Unavailable','NotAttempted','Cancelled' -or $answer -cnotin ($answers + 'Unknown' + 'NotAttempted')) {
    throw 'Invalid diagnostic trial.'
  }
  $reason = $Trial['MissingReason']
  if ($reason -and $reason -cnotin 'ForegroundUnstable','GuiQueryFailed','FocusMissing','FocusProcessMismatch','ProcessChanged',
    'FocusThreadChanged','WindowChanged','FocusWindowChanged','TargetUnavailable','LockNotObserved','WrongSession','Cancelled',
    'ObservationIncomplete','ObservationInterrupted','TipNotInstalled','TipNoReply','TipUnmatched') {
    throw 'Invalid diagnostic trial reason.'
  }
  $method = $Trial['Method']
  if ($method -and ($operation -cne 'Toggle' -or $method -cnotin 'US','JIS','Unknown')) { throw 'Invalid toggle method.' }
  $pairId = $Trial['PairId']
  if ($null -ne $pairId -and $pairId -notmatch '^[1-9][0-9]{0,3}$') { throw 'Invalid diagnostic trial pair ID.' }

  $symptom = switch ($operation) {
    'Toggle' { 'Toggle' }
    'ObserveX' { 'ImeX' }
    default { 'ImeButton' }
  }
  return [ordered]@{
    id = [int] $Trial['Id']; pairId = if ($null -ne $pairId) { [int] $pairId }
    symptom = $symptom; operation = $operation; locked = $Trial['Locked']; status = $status
    answer = $answer; method = $method; missingReason = $reason
  }
}

function Convert-ImmediateTrial([Collections.IDictionary] $Trial) {
  $report = Get-TrialMetadata $Trial
  $target = @{ ProcessId = 0; ThreadId = 0; StartUtc = $null; EndUtc = $null }
  if ($Trial['ProcessId'] -match '^[1-9][0-9]{0,9}$' -and $Trial['ThreadId'] -match '^[1-9][0-9]{0,9}$' -and
    $Trial['StartUtc'] -and $Trial['EndUtc']) {
    try {
      $start = [DateTimeOffset] $Trial['StartUtc']
      $end = [DateTimeOffset] $Trial['EndUtc']
      $target = @{ ProcessId = [uint32] $Trial['ProcessId']; ThreadId = [uint32] $Trial['ThreadId']; StartUtc = $start; EndUtc = $end }
    } catch { throw 'Invalid diagnostic trial target or window.' }
    if ($start -ge $end) { throw 'Invalid diagnostic trial window.' }
  } elseif ($report.status -ceq 'Recorded') { throw 'Missing diagnostic trial target or window.' }

  $report.win32Available = $false
  $report.events = $null
  $report.eventsUnavailableReason = if ($report.status -ceq 'NotAttempted') { 'NotAttempted' } else { 'Win32Unavailable' }
  $report.tip = 'NotRequested'
  return @{ Report = $report; Target = $target }
}

# Only emit fixed labels and record numbers. Raw rows may include device identifiers.
function Get-DiagnosticStage($Row) {
  if ($Row.source -ceq 'win32') {
    switch -CaseSensitive ($Row.event) {
      'toggle.down' { return 'RawDown' }
      'toggle.up' { return 'RawUp' }
    }
  }
  if ($Row.source -cne 'mozkey') { return }
  $fields = $Row.details.Split(' ')
  switch -CaseSensitive ($Row.event) {
    'tip.focus.thread_return' {
      if ($Row.details -cmatch '^hr=-[0-9]+ ') { return 'FocusQueryFailed' }
      return 'ThreadReturn'
    }
    'tip.focus.document_top' { return 'DocumentTop' }
    'tip.context.registered' {
      if ($Row.details -ceq 'source=1 edit=1 layout=1') { return 'Registered' }
      if ($Row.details -cmatch '^source=[01] edit=[01] layout=[01]$') { return 'MissingSink' }
    }
    'tip.context.recovery' {
      switch -CaseSensitive ($Row.details) {
        'document=1 managed=1' { return 'Recovered' }
        'document=1 managed=0' { return 'RecoveryFailed' }
        'document=0 managed=0' { return 'DocumentUnconfirmed' }
      }
    }
    { $_ -cin 'tip.keyboard.test_down','tip.keyboard.down','tip.keyboard.preserved' } {
      $unmanaged = 'context=1' -cin $fields -and 'managed=0' -cin $fields
      if ($Row.event -ceq 'tip.keyboard.test_down') {
        if ($unmanaged) { return 'UnmanagedTest' }
        return 'TestCallback'
      }
      if ($Row.event -ceq 'tip.keyboard.preserved') {
        if ($unmanaged) { return 'UnmanagedPreserved' }
        return 'PreservedCallback'
      }
      if ($unmanaged) { return 'UnmanagedKey' }
      return 'KeyCallback'
    }
    'tip.keyboard.observation' {
      if ($Row.details -ceq 'tested=0 down=0 preserved=0 toggle=0') { return 'NoCallbackObserved' }
      if ('toggle=0' -cin $fields) { return 'OtherCallback' }
      if ('toggle=1' -cin $fields) { return 'ToggleObserved' }
    }
    'tip.keyboard.test_down_result' {
      if ($Row.details -cmatch '(^| )hr=-[0-9]+ ') { return 'TestKeyError' }
      if ('eaten=0' -cin $fields) { return 'TestDeclined' }
      if ('eaten=1' -cin $fields) { return 'TestAccepted' }
    }
    { $_ -cin 'tip.keyboard.down_result','tip.keyboard.preserved_result' } {
      if ($Row.details -cmatch '(^| )hr=-[0-9]+ ') { return 'KeyError' }
      if ('eaten=0' -cin $fields) { return 'NotConsumed' }
      if ('eaten=1' -cin $fields) { return 'Consumed' }
    }
    'tip.keyboard.process_result' {
      if ('succeeded=0' -cin $fields) { return 'KeyProcessingFailed' }
      if ('server_requested=1' -cin $fields) { return 'ServerRequested' }
    }
    'tip.button.left' { return 'LeftClick' }
    'tip.button.right' { return 'RightClick' }
    'tip.button.popup_call' { return 'PopupRequested' }
    'tip.mode.context' {
      if ($Row.details -cmatch '^hr=-[0-9]+ ') { return 'ContextQueryFailed' }
      if ($Row.details -ceq 'hr=0 context=1 managed=0') { return 'UnmanagedMode' }
      if ($Row.details -cne 'hr=0 context=1 managed=1') { return 'ContextUnconfirmed' }
    }
    'tip.mode.edit_result' { if ($Row.details -cmatch '^hr=-[0-9]+$') { return 'EditFailed' } }
    'tip.mode.edit_request' { if ($Row.details -cmatch '(^| )(session_)?hr=-[0-9]+ ') { return 'EditRequestFailed' } }
    'tip.mode.server_command' {
      if ('sent=0' -cin $fields) { return 'SendFailed' }
      if ('sent=1' -cin $fields) { return 'Sent' }
    }
    'tip.mode.open_change' {
      if ('open=1' -cin $fields) { return 'Open' }
      if ('open=0' -cin $fields) { return 'Closed' }
    }
  }
}

function Read-TrialTimeline($Archive, $Trial, $Result) {
  $csv = Read-ReportEntry $Archive "trial-$($Trial.id)/timeline.csv" 4MB
  if ([regex]::Matches($csv, '\n').Count -gt 20001) { throw 'Too many rows.' }
  $rows = @($csv | ConvertFrom-Csv -WarningAction Stop)
  if (!$rows.Count) { throw 'Invalid timeline length.' }
  $first = $rows[0]
  if ($first.source -cne 'win32' -or $first.event -cne 'baseline' -or $first.details -cnotmatch '(^| )stable=True( |$)' -or
      $first.pid -notmatch '^[1-9][0-9]*$' -or $first.tid -notmatch '^[1-9][0-9]*$') { throw 'Invalid baseline.' }

  $bounds = @()
  $edges = @()
  $snapshots = @()
  $builds = @()
  $evidence = [Collections.Generic.List[object]]::new()
  $previous = [DateTimeOffset]::MinValue
  $line = 1
  foreach ($row in $rows) {
    ++$line
    if ($bounds.Count -gt 6 -or $snapshots.Count -gt 2 -or $builds.Count -gt 2) {
      if ($Result.quality -ceq 'Paired') { $Result.quality = 'Unconfirmed' }
      return
    }
    $time = ConvertTo-TraceTimestamp $row.utc
    if ($time -lt $previous) { throw 'Unordered timeline.' }
    $previous = $time
    if ($row.source -ceq 'win32' -and $row.event -ceq 'target.retry') { $Result.manualReturn = $true }
    if ($row.source -ceq 'win32' -and $row.event -cin 'session.lock','session.unlock') { $bounds += $row.event; continue }
    if ($row.pid -cne $first.pid -or $row.tid -cne $first.tid) { continue }
    if ($row.source -ceq 'win32' -and $row.event -cin 'before','tip.reply','after') {
      $bounds += $row.event
      if ($row.event -cne 'tip.reply' -or $row.details -ceq 'Acknowledged') { $edges += $time }
    }
    if ($row.source -ceq 'mozkey' -and $row.event -cin 'tip.focus.snapshot','tip.diagnostic.build') {
      $sample = @{ instant = $time; details = $row.details }
      if ($row.event -ceq 'tip.focus.snapshot') { $snapshots += $sample } else { $builds += $sample }
    }
    $stage = Get-DiagnosticStage $row
    if ($stage) { $evidence.Add(@{ row = $line; stage = $stage }) }
  }
  $Result.evidence = $evidence
  if ($Result.quality -cne 'Paired') { return }
  $Result.quality = 'Unconfirmed'
  $expected = if ($Trial.locked) { 'session.lock,session.unlock,' } else { '' }
  if (($bounds -join ',') -cne ($expected + 'before,tip.reply,after,tip.reply') -or
      $snapshots.Count -ne 2 -or $builds.Count -ne 2 -or $builds[0].details -cne $builds[1].details -or
      $builds[0].details -cnotmatch '^version=10400 recovery=[01]$') { return }
  if ($edges.Count -ne 4 -or $edges[1] -ge $edges[2]) { return }
  foreach ($i in 0,1) {
    $start = $edges[2*$i]
    $end = $edges[2*$i+1]
    if ($builds[$i].instant -lt $start -or $snapshots[$i].instant -gt $end -or
      $builds[$i].instant -gt $snapshots[$i].instant -or !(Test-FocusSnapshot $snapshots[$i].details -RequireContext)) { return }
  }
  $Result.quality = 'Paired'
  $Result.recovery = [int]($builds[0].details -ceq 'version=10400 recovery=1')
  $Result.before = [int]($snapshots[0].details.Split(' ') -ccontains 'managed=1')
  $Result.after = [int]($snapshots[1].details.Split(' ') -ccontains 'managed=1')
}

function Read-ImmediateReport($Path) {
  if ([IO.FileInfo]::new($Path).Length -gt 64MB) { throw 'Archive too large.' }
  $archive = [IO.Compression.ZipFile]::OpenRead($Path)
  try {
    $report = Read-ReportEntry $archive 'capture.json' 2MB | ConvertFrom-Json -AsHashtable -Depth 8
    if ($report.schema -isnot [long] -or $report.schema -ne 1 -or $report.traceComplete -isnot [bool] -or
      $report.trials -isnot [array] -or !$report.trials.Count -or $report.trials.Count -gt 32 -or
      $report.keyboard -cnotin 'Internal','External','Unknown' -or $report.layout -cnotin 'US','JIS','Unknown' -or
      $report.target -cnotin 'Internal','External') { throw 'Invalid capture.' }
    $seen = @{}
    $trials = foreach ($trial in $report.trials) {
      if ($trial -isnot [Collections.IDictionary] -or $trial.tip -isnot [string]) { throw 'Invalid trial record.' }
      $fields = @{}
      foreach ($key in 'id','pairId','operation','locked','status','answer','method','missingReason') {
        $value = $trial[$key]
        if ($null -ne $value -and $value -isnot [string] -and $value -isnot [long] -and $value -isnot [bool]) { throw 'Invalid trial value.' }
        $fields[$key] = $value
      }
      $result = Get-TrialMetadata $fields
      if ($seen.ContainsKey($result.id)) { throw 'Duplicate trial.' }
      $seen[$result.id] = $true
      $result.quality = if ($result.status -cne 'Recorded') { $result.status }
        elseif (!$report.traceComplete) { 'IncompleteTrace' }
        elseif ($trial.tip -ceq 'Paired' -and $trial.events -is [Collections.IDictionary] -and
          $trial.events.mozkey -is [long] -and $trial.events.mozkey -ge 4) { 'Paired' }
        else { 'Unconfirmed' }
      $result.manualReturn = $false
      $result.recovery = $result.before = $result.after = $null
      $result.evidence = @()
      if ($result.status -ceq 'Recorded') { Read-TrialTimeline $archive $trial $result }
      $result
    }
    return [ordered]@{ keyboard = $report.keyboard; layout = $report.layout; target = $report.target
      traceComplete = $report.traceComplete; trials = @($trials) }
  } finally { $archive.Dispose() }
}

function Get-FocusPair($Report, $Operation, $Recovery) {
  $trials = @($Report.trials | Where-Object { $_.operation -ceq $Operation -and $_.status -ceq 'Recorded' })
  if ($trials.Count -ne 2) { return }
  $baseline, $locked = $trials
  if ($baseline.locked -or !$locked.locked -or !$baseline.pairId -or $baseline.pairId -ne $locked.pairId -or
    $baseline.id -ge $locked.id -or $locked.manualReturn -or $baseline.manualReturn) { return }
  foreach ($trial in $trials) {
    if ($trial.quality -cne 'Paired' -or $trial.recovery -ne $Recovery) { return }
    if ($Operation -ceq 'Toggle' -and $trial.method -cnotin 'US','JIS') { return }
  }
  $ok = if ($Operation -ceq 'Toggle') { 'Hiragana' } else { 'Switched' }
  $failed = if ($Operation -ceq 'Toggle') { 'A' } else { 'NoChange' }
  if ($baseline.method -cne $locked.method -or $baseline.answer -cne $ok -or $locked.answer -cnotin $ok,$failed) { return }
  return $locked
}

function Test-RecoveryPath($Stock, $Patched) {
  if ($Stock.before -ne 0 -or $Stock.after -ne 0 -or $Patched.before -ne 0 -or $Patched.after -ne 1) { return $false }
  $missing = if ($Stock.operation -ceq 'Toggle') {
    'UnmanagedTest','UnmanagedKey','UnmanagedPreserved'
  } else { 'UnmanagedMode' }
  $before = @($Stock.evidence | Where-Object { $_.stage -cin $missing })
  $after = @($Patched.evidence | Where-Object { $_.stage -cin $missing })
  $recovered = @($Patched.evidence | Where-Object stage -ceq 'Recovered')
  return $before.Count -gt 0 -and $after.Count -gt 0 -and $recovered.Count -eq 1 -and
    $after[0].row -lt $recovered[0].row
}

function Compare-FocusRecovery($Stock, $Patched) {
  $sameSetup = $Stock.keyboard -cne 'Unknown' -and $Stock.keyboard -ceq $Patched.keyboard -and
    $Stock.layout -cne 'Unknown' -and $Stock.layout -ceq $Patched.layout -and $Stock.target -ceq $Patched.target
  $comparisons = foreach ($operation in 'Toggle','ClickLeft') {
    if ($operation -cnotin $Stock.trials.operation -and $operation -cnotin $Patched.trials.operation) { continue }
    $left = Get-FocusPair $Stock $operation 0
    $right = Get-FocusPair $Patched $operation 1
    $outcome = if (!$sameSetup -or !$left -or !$right -or $left.method -cne $right.method) { 'Inconclusive' }
      elseif ($left.answer -ceq $right.answer) { 'SameAnswer' }
      elseif ($left.answer -cin 'A','NoChange' -and (Test-RecoveryPath $left $right)) { 'RecoveryObserved' }
      else { 'AnswerChanged' }
    [ordered]@{ operation = $operation; outcome = $outcome }
  }
  return [ordered]@{ comparisons = @($comparisons); stock = $Stock; patched = $Patched }
}

function Get-ImmediateCaptureItem($Path, [switch] $Directory) {
  if (!(Test-Path -LiteralPath $Path)) { return }
  $item = Get-Item -LiteralPath $Path -Force
  if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint -or $item.PSIsContainer -ne $Directory.IsPresent) {
    throw 'Invalid diagnostic capture source.'
  }
  return $item
}

function Add-ImmediateTrialArchive($Trial, $Path, $Stage, $Trace) {
  if ($Trial.Report.status -ceq 'NotAttempted') { return }
  $name = "trial-$($Trial.Report.id)"
  $trialFolder = Get-ImmediateCaptureItem (Join-Path $Path $name) -Directory
  $samples = if ($trialFolder) { Get-ImmediateCaptureItem (Join-Path $trialFolder.FullName 'win32.csv') }
  if (!$samples -or !(Import-Csv -LiteralPath $samples.FullName | Select-Object -First 1)) { return }

  $staging = New-Item -ItemType Directory -Path (Join-Path $Stage $name)
  $sources = @($samples)
  if ($Trace -and $Trial.Target.ProcessId) { $sources += $Trace }
  $null = Get-SharedFiles $sources $staging.FullName $Trial.Target
  $Trial.Report.win32Available = $true
  $eventPath = Join-Path $staging.FullName 'events.csv'
  $hasEvents = [IO.File]::Exists($eventPath)
  $Trial.Report.eventsUnavailableReason = if (!$Trace) { 'TraceUnavailable' } elseif (!$hasEvents) { 'TargetUnconfirmed' }
  if ($hasEvents) {
    $names = @{ mozkey = 'mozkey'; 'windows-tsf-msctf' = 'windowsTsf'; 'windows-tsf-ui' = 'windowsTsfUi' }
    $counts = [ordered]@{ mozkey = 0; windowsTsf = 0; windowsTsfUi = 0 }
    Import-Csv -LiteralPath $eventPath | ForEach-Object { $counts[$names[$_.source]]++ }
    $Trial.Report.events = $counts
    Get-Item -LiteralPath $eventPath
  }
  $Trial.Report.tip = Export-InputTimeline $staging.FullName -CheckTip -Structured -SkipEvents:(!$hasEvents)
  Get-Item -LiteralPath (Join-Path $staging.FullName 'win32.csv'), (Join-Path $staging.FullName 'timeline.csv')
}

function Save-ImmediateDiagnosis($Path, [Collections.IDictionary] $Diagnosis, [scriptblock] $ReadPassword) {
  $folder = Get-ImmediateCaptureItem $Path -Directory
  if (!$folder -or $Diagnosis['Keyboard'] -cnotin 'Internal','External','Unknown' -or $Diagnosis['Layout'] -cnotin 'US','JIS','Unknown' -or
    $Diagnosis['Target'] -cnotin 'Internal','External' -or $Diagnosis['Encrypt'] -isnot [bool] -or $Diagnosis['TraceComplete'] -isnot [bool]) {
    throw 'Invalid immediate diagnosis.'
  }
  $trials = @($Diagnosis['Trials'] | ForEach-Object { Convert-ImmediateTrial $_ })
  if (!$trials.Count -or @($trials.Report.id | Select-Object -Unique).Count -ne $trials.Count) { throw 'Invalid trial IDs.' }
  $zip = Join-Path $folder.FullName 'diagnostics.zip'
  if (Test-Path -LiteralPath $zip) { throw '診断 ZIP が既にあります。' }
  if ($Diagnosis['Encrypt'] -and !$ReadPassword) { throw 'ZIP のパスワードを入力してください。' }

  $trace = Get-ImmediateCaptureItem (Join-Path $folder.FullName 'events.csv')
  $stage = New-Item -ItemType Directory -Path (Join-Path $folder.FullName ([IO.Path]::GetRandomFileName()))
  $temp = Join-Path $folder.FullName ([IO.Path]::GetRandomFileName())
  try {
    $files = @(foreach ($trial in $trials) { Add-ImmediateTrialArchive $trial $folder.FullName $stage.FullName $trace })
    $report = [ordered]@{
      schema = 1; keyboard = $Diagnosis['Keyboard']; layout = $Diagnosis['Layout']; target = $Diagnosis['Target']
      traceComplete = [bool] ($trace -and $Diagnosis['TraceComplete']); trials = @($trials.Report)
    }
    $index = Join-Path $stage.FullName 'capture.json'
    [IO.File]::WriteAllText($index, ($report | ConvertTo-Json -Depth 6), $utf8)
    $files += Get-Item -LiteralPath $index
    $password = { try { & $ReadPassword } catch { throw 'ZIP の暗号化を中止しました。' } }.GetNewClosure()
    Write-CaptureZip $files $temp $stage.FullName -Encrypt:$Diagnosis['Encrypt'] -ReadPassword $password
    [IO.File]::Move($temp, $zip)
    return @{ Path = $zip; Report = $report }
  } finally {
    [IO.File]::Delete($temp)
    Remove-Item -LiteralPath $stage.FullName -Recurse -Force
  }
}

function Test-RecordingActive($Deadline, $StopRequest) {
  return ($null -eq $Deadline -or (Get-ActiveTime) -lt $Deadline) -and
    -not (Test-Path -LiteralPath $StopRequest -PathType Leaf)
}

function Read-GuidedKey($Prompt, [string[]] $Choices, $Deadline, $StopRequest) {
  Write-Information $Prompt
  while (Test-RecordingActive $Deadline $StopRequest) {
    if ([Console]::KeyAvailable) {
      $key = [Console]::ReadKey($true).KeyChar.ToString()
      if ($key -in $Choices) { return $key }
    } else {
      Start-Sleep -Milliseconds 100
    }
  }
}

function Wait-GuidedSnapshot($Deadline, $StopRequest, $Seconds, [string] $Prompt) {
  if ($Seconds -gt 0) {
    if (-not $Prompt) { $Prompt = "対象の入力欄に戻ってください。$Seconds 秒後に入力欄の状態を記録します。" }
    Write-Information $Prompt
    $snapshotAt = (Get-ActiveTime) + [uint64] [TimeSpan]::FromSeconds($Seconds).Ticks
    while ((Get-ActiveTime) -lt $snapshotAt -and (Test-RecordingActive $Deadline $StopRequest)) {
      Start-Sleep -Milliseconds 100
    }
  }
  return Test-RecordingActive $Deadline $StopRequest
}

function Invoke-GuidedRecording($Capture, $Deadline, $StopRequest, $SnapshotDelay) {
  $phases = @{ b = 'baseline'; s = 'stuck'; n = 'notepad' }
  $operations = [ordered]@{
    alt = '左 Alt＋バッククォートで入力モードが切り替わりましたか？'
    left = 'IME ボタンの左クリックで入力モードが切り替わりましたか？'
    right = 'IME ボタンの右クリックでメニューが開きましたか？'
  }
  while (Test-RecordingActive $Deadline $StopRequest) {
    Write-Information '対象の入力欄で左 Alt＋バッククォートと IME ボタンの左右クリックを試し、この画面に戻ってください。'
    $choice = Read-GuidedKey '結果を記録する場面を選んでください。 [B] ロック前  [S] 解除後の同じ欄  [N] 新しいメモ帳  [Q] 終了' `
      @('b', 's', 'n', 'q') $Deadline $StopRequest
    if (-not $choice -or $choice -eq 'q') { return }
    $phase = $phases[$choice]

    foreach ($operation in $operations.Keys) {
      $prompt = "$($operations[$operation]) [Y] はい  [N] いいえ  [U] 未確認  [Q] 終了"
      $answer = Read-GuidedKey $prompt @('y', 'n', 'u', 'q') $Deadline $StopRequest
      if (-not $answer -or $answer -eq 'q') { return }
      if ($answer -eq 'u') { continue }
      $outcome = if ($operation -eq 'right') {
        if ($answer -eq 'y') { 'MenuOpens' } else { 'NoMenu' }
      } else {
        if ($answer -eq 'y') { 'Works' } else { 'Fails' }
      }
      $null = Write-CaptureObservation $Capture.Path "$phase-$operation" $outcome 0 -ResultOnly
    }

    if (-not (Wait-GuidedSnapshot $Deadline $StopRequest $SnapshotDelay)) { return }
    $null = Write-CaptureObservation $Capture.Path "$phase-after" 'Observed' 0
  }
}

function Send-FocusSafeAcknowledgement {
  try { [System.Media.SystemSounds]::Beep.Play() }
  catch { Write-Verbose '確認音を再生できませんでした。' }
}

function Wait-CaptureHotkey($Listener, $Deadline, $StopRequest) {
  while (Test-RecordingActive $Deadline $StopRequest) {
    $press = $Listener.Read()
    if ($null -ne $press) { return $press }
    Start-Sleep -Milliseconds 100
  }
}

function Invoke-SymptomRecording($Capture, $Listener, $Deadline, $StopRequest) {
  Write-Information @'
待機を開始しました。症状に気づいたら、入力欄を離れずに Ctrl+Shift+F9 を押してください。
状態を保存したら自動で終了します。症状の記録を付けずに終えるには Ctrl+Shift+F11 を押してください。
'@

  $press = Wait-CaptureHotkey $Listener $Deadline $StopRequest
  if ($null -eq $press -or $press.Number -ne 9) { return }
  $null = Write-CaptureObservation $Capture.Path 'symptom-observed' 'Observed' 0 -MarkerUtc $press.ReceivedAt
  Write-Information "症状に気づいた時刻を記録しました。"
  Send-FocusSafeAcknowledgement
}

function Invoke-FocusSafeRecording($Capture, $Listener, $Deadline, $StopRequest, [switch] $ImeX, [switch] $TipSnapshot) {
  if ($TipSnapshot) {
    Write-Information @"
空の入力欄にカーソルを置き、Mozkey を選びます。
Alt＋バッククォートで切り替わることを確認し、A に戻して Ctrl＋Shift＋F8 を押します。
「診断 DLL が応答しました」と出たら、Win+L でロックして解除します。
解除直後に Alt＋バッククォートを1回試します。
  Ctrl＋Shift＋F9   A のまま切り替わらない
  Ctrl＋Shift＋F10  A から切り替わる
続けて IME ボタンの左クリックと右クリックを各1回試し、Ctrl＋Shift＋F11 で保存します。
"@
    $observations = @{
      8 = 'baseline-after', 'Observed', 'ロック前の状態を記録しました。'
      9 = 'unlock-a-stuck', 'SymptomConfirmed', '解除後に A のまま切り替わらない状態を記録しました。'
      10 = 'unlock-a-recovered', 'SymptomNotObserved', '解除後に切り替わる状態を記録しました。'
    }
  } elseif ($ImeX) {
    Write-Information @'
待機を開始しました。Zed の入力欄にカーソルを置いたまま、タスクバーの IME 表示を確認してください。
  Ctrl+Shift+F8   Ｘなしを記録
  Ctrl+Shift+F9   Ｘありを記録
  Ctrl+Shift+F11  記録を止めて保存
'@
    $observations = @{
      8 = 'ime-x-absent', 'Observed', 'Ｘなしを記録しました。'
      9 = 'ime-x-present', 'Observed', 'Ｘありを記録しました。'
    }
  } else {
    Write-Information @'
記録を開始しました。PowerShell は開いたまま、空の入力欄にカーソルを置いてください。
ロック解除後は同じ欄で左 Alt＋バッククォートを試します。
続けて IME ボタンの左クリック、ホバー、右クリックを確認します。
入力欄にカーソルを置いたまま Ctrl＋Shift と次のキーを押してください。
  F8   ロック前の状態を記録
  F9   解除後に4つの症状がそろった
  F10  解除後に4項目を確認したが、症状はそろわなかった
  F11  記録を止めて保存
記録すると、この画面に結果が出ます。Windows の効果音が有効なら音も鳴ります。
'@
    $observations = @{
      8 = 'baseline-after', 'Observed', 'ロック前の記録を保存しました。'
      9 = 'unlock-symptom', 'SymptomConfirmed', '症状ありの記録を保存しました。'
      10 = 'unlock-no-symptom', 'SymptomNotObserved', '症状がそろわなかった記録を保存しました。'
    }
  }

  $recorded = @{}
  while ($null -ne ($press = Wait-CaptureHotkey $Listener $Deadline $StopRequest)) {
    if ($press.Number -eq 11) { break }
    if (-not $observations.ContainsKey($press.Number)) { continue }

    $stepName, $outcome, $message = $observations[$press.Number]
    $null = Write-CaptureObservation $Capture.Path $stepName $outcome 0 -MarkerUtc $press.ReceivedAt -TipSnapshot:$TipSnapshot
    $recorded[$press.Number] = $true
    Write-Information "$message"
    Send-FocusSafeAcknowledgement
  }
  if ($ImeX) {
    if (-not ($recorded[8] -and $recorded[9])) {
      Write-Warning 'ＸありとＸなしの両方がそろっていません。取れた記録は保存先で確認できます。'
    }
  } elseif (-not ($recorded[9] -or $recorded[10])) {
    Write-Warning 'ロック解除後の結果は記録されていません。取れたログは保存先で確認できます。'
  }
}

function Read-DiagnosisChoice {
  if ([Console]::IsInputRedirected) { throw '症状を選ぶには、キー入力できる PowerShell で実行してください。' }
  Write-Information @'
いま起きている症状は？
  1  IME が「A」から「あ」に切り替わらない (案内後の1操作分のキーコードを記録)
     外付けで試す場合は 1E、内蔵なら 1I、指定しない場合は 1
  2  入力欄にカーソルがあるのに、IME に「×」が出る
  Q  終了

先に対象アプリとこの画面を並べ、パスワードや個人情報を含まない空の入力欄を用意してください。
番号を選んだら対象アプリに戻り、この画面の案内を待ってください。
'@
  do {
    $answer = Read-Host '1E、1I、1、2、Q のいずれかを入力して Enter を押してください'
    if ($null -eq $answer) { return 'q' }
  } until ($answer.Trim() -in @('1','1E','1I','2','q'))
  return $answer.Trim()
}

function Wait-SessionUnlock($Deadline, $StopRequest, $Rows, [scriptblock] $OnPrompt, [scriptblock] $IsCancelled) {
  $id = "Mozkey472-$([Guid]::NewGuid())"
  Register-ObjectEvent -InputObject ([Microsoft.Win32.SystemEvents]) -EventName SessionSwitch -SourceIdentifier $id
  try {
    if ($OnPrompt) { & $OnPrompt 'Lock' }
    else { Write-Information 'Win+L でロックしてください。解除後はキーもマウスも操作せず、次の案内を待ってください。' }
    $locked = $false
    while ((Test-RecordingActive $Deadline $StopRequest) -and !($IsCancelled -and (& $IsCancelled))) {
      $notice = Wait-Event -SourceIdentifier $id -Timeout 1
      if (-not $notice) { continue }
      Remove-Event -EventIdentifier $notice.EventIdentifier
      if (!$locked -and $notice.SourceEventArgs.Reason -eq 'SessionLock') {
        Add-InputSample $Rows 'session.lock' -Time $notice.TimeGenerated
        $locked = $true
      }
      if ($locked -and $notice.SourceEventArgs.Reason -eq 'SessionUnlock') {
        Add-InputSample $Rows 'session.unlock' -Time $notice.TimeGenerated
        return (Test-RecordingActive $Deadline $StopRequest) -and !($IsCancelled -and (& $IsCancelled))
      }
    }
    return $false
  } finally {
    Unregister-Event -SourceIdentifier $id
    Remove-Event -SourceIdentifier $id -ErrorAction SilentlyContinue
  }
}

function Get-InputTargetMismatch($Target, $State) {
  if (-not $State.ForegroundStableDuringRead) { return 'ForegroundUnstable' }
  if (-not $State.GuiFocusQuerySucceeded) { return 'GuiQueryFailed' }
  if (-not $State.FocusPresent -or -not $State.FocusThreadId) { return 'FocusMissing' }
  if ($State.ForegroundProcessId -ne $State.FocusProcessId) { return 'FocusProcessMismatch' }
  if (-not $State.ForegroundProcessId -or $State.ForegroundProcessId -ne $Target.ForegroundProcessId) { return 'ProcessChanged' }
  if ($State.FocusThreadId -ne $Target.FocusThreadId) { return 'FocusThreadChanged' }
  if ($State.Window -ne $Target.Window) { return 'WindowChanged' }
  if ($State.FocusWindow -ne $Target.FocusWindow) { return 'FocusWindowChanged' }
  return $null
}

function Initialize-ToggleListener {
  Import-InteropType 'Mozkey472Toggle'
}

function New-ToggleListener {
  return [Mozkey472Toggle]::new()
}

function Request-InputSnapshot($State, $Phase, $Token) {
  return [Mozkey472Snapshot]::RequestTipSnapshot($State.Window, $State.ForegroundProcessId, $State.FocusThreadId, $Phase, $Token)
}

function Add-InputSample($Rows, $Name, $State, $Details, [DateTime] $Time = [DateTime]::UtcNow, $Reason) {
  if ($State -and -not $Details) {
    $Details = "stable=$($State.ForegroundStableDuringRead) gui=$($State.GuiFocusQuerySucceeded) " +
      "focus=$($State.FocusPresent) caret=$($State.CaretPresent) menu=$($State.GuiMenuActive) " +
      "owner=$($State.GuiMenuOwnerPresent) layout=$($State.KeyboardLayout)"
    if ($Reason) { $Details += " reason=$Reason" }
    if ($Reason -eq 'GuiQueryFailed') { $Details += " guiError=$($State.GuiFocusQueryError)" }
  }
  $Rows.Add([pscustomobject]@{
    utc = $Time.ToUniversalTime().ToString("yyyy-MM-dd'T'HH:mm:ss.fff'Z'", [Globalization.CultureInfo]::InvariantCulture)
    pid = if ($State) { $State.ForegroundProcessId }
    tid = if ($State) { $State.FocusThreadId }
    source = 'win32'
    event = $Name
    details = $Details
  })
}

function Save-InputBoundary($Rows, $Name, $State, [switch] $TipSnapshot, [int] $Token = 0, [switch] $Quiet) {
  Add-InputSample $Rows $Name $State
  if (-not $TipSnapshot) { return $true }

  # Zero keeps X and ordinary snapshots passive. Pair the two A requests.
  $phase = if (!$Token) { 0 } elseif ($Name -eq 'before') { 1 } else { 2 }
  $reply = Request-InputSnapshot $State $phase $Token
  Add-InputSample $Rows 'tip.reply' $State $reply
  if ($reply -eq 'Acknowledged') { return $true }

  if (!$Quiet) { Write-Warning "内部状態を取得できません ($Name / $reply)。入力先と診断 DLL を確認してください。" }
  return $false
}

function Get-InputProcessName($ProcessId) {
  if (!$ProcessId) { return }
  $process = Get-Process -Id $ProcessId -ErrorAction SilentlyContinue
  if ($process) {
    try { return $process.ProcessName }
    catch { return }
    finally { $process.Dispose() }
  }
}

function Wait-DiagnosisTarget($Rows, $Name, $Deadline, $StopRequest) {
  $state = Get-InputState
  if (!$Name) { return $state }

  # Allow a late switch from the launcher. Never retarget after locking.
  $until = (Get-ActiveTime) + [TimeSpan]::FromSeconds(10).Ticks
  $prompted = $false
  while (Test-RecordingActive $Deadline $StopRequest) {
    $reason = Get-InputTargetMismatch $state $state
    if (!$reason) {
      $actual = Get-InputProcessName $state.ForegroundProcessId
      if (!$actual) { $reason = 'ProcessNameUnavailable' }
      elseif (![string]::Equals($actual, $Name, [StringComparison]::OrdinalIgnoreCase)) { $reason = 'TargetProcessMismatch' }
      else {
        $verified = Get-InputState
        $reason = Get-InputTargetMismatch $state $verified
        if (!$reason) {
          $verified['Application'] = $actual
          return $verified
        }
      }
    }
    if ((Get-ActiveTime) -ge $until) {
      Add-InputSample $Rows 'target.unavailable' -Details "reason=$reason"
      Write-Warning "指定したアプリ $Name の入力欄を確認できません ($reason)。比較を中止します。"
      return
    }
    if (!$prompted) {
      Write-Information "10秒以内に $Name の空の入力欄に戻ってください。まだロックしないでください。"
      $prompted = $true
    }
    Start-Sleep -Milliseconds 100
    $state = Get-InputState
  }
}

function Wait-InputReturn($Rows, $Target, $Deadline, $StopRequest, [scriptblock] $OnPrompt, [scriptblock] $IsCancelled) {
  if (-not (Wait-SessionUnlock $Deadline $StopRequest $Rows $OnPrompt $IsCancelled)) {
    if (!$OnPrompt) { Write-Warning '解除を確認する前に記録が終了しました。' }
    return
  }
  $state = Get-InputState -Immediate:([bool]$OnPrompt)
  Add-InputSample $Rows 'unlock' $state
  $limit = (Get-ActiveTime) + [TimeSpan]::FromSeconds(5).Ticks
  $retried = $false
  while ($true) {
    $reason = if ($OnPrompt) { Get-ImmediateTargetMismatch $Target $state }
    else { Get-InputTargetMismatch $Target $state }
    if (-not $reason) { return $state }
    if (!(Test-RecordingActive $Deadline $StopRequest) -or ($IsCancelled -and (& $IsCancelled))) { return }
    if ((Get-ActiveTime) -ge $limit) {
      if ($retried) { return $state }
      Add-InputSample $Rows 'target.retry' $state -Reason $reason
      if ($OnPrompt) { & $OnPrompt 'TargetRetry' $reason }
      else { Write-Information '10秒以内にロック前の空の入力欄に戻ってください。文字を入力せず、次の案内を待ってください。' }
      $retried = $true
      $limit = (Get-ActiveTime) + [TimeSpan]::FromSeconds(10).Ticks
    }
    Start-Sleep -Milliseconds 50
    $state = Get-InputState -Immediate:([bool]$OnPrompt)
  }
}

function Watch-InputChanges($Rows, $Target, $Symptom, $Deadline, $StopRequest) {
  $listener = $null
  try {
    if ($Symptom -eq 'A') {
      $listener = New-ToggleListener
      $ready = Get-InputState
      if (Get-InputTargetMismatch $Target $ready) { return $ready }
      if (-not (Test-RecordingActive $Deadline $StopRequest)) { return }
      Write-Information '次の1操作を記録します。Raw Input の仮想キーコード (vk)、スキャンコード (scan)、フラグ (flags) を表示します。'
      $listener.Start()
      $ready = Get-InputState
      if (Get-InputTargetMismatch $Target $ready) { return $ready }
      if (-not (Test-RecordingActive $Deadline $StopRequest)) { return }
      $listener.MarkPrompt()
      Write-Information '左 Alt を押したまま「~」のキー (US 配列で 1 の左) を Shift なしで1回押し、両方を離してください。10秒間はほかの入力をせず、IME の表示を確認してください。'
    } else {
      Write-Information '「×」が出ているか確認してください。キーやマウスを操作せず、10秒間待ってください。'
    }
    return Read-InputChanges $Rows $Target $listener $Deadline $StopRequest
  } finally {
    if ($listener) { $listener.Dispose() }
  }
}

function Read-InputChanges($Rows, $Target, $Listener, $Deadline, $StopRequest, [scriptblock] $IsCancelled,
    [switch] $Immediate, [switch] $AllowTaskbar) {
  $end = (Get-ActiveTime) + [TimeSpan]::FromSeconds(10).Ticks
  $previous = $Target
  $away = $false
  while ((Test-RecordingActive $Deadline $StopRequest) -and !($IsCancelled -and (& $IsCancelled))) {
    $current = Get-InputState -Immediate:$Immediate
    if ($AllowTaskbar -and $current.IsTaskbar -and $current.ForegroundStableDuringRead) {
      if (!$away) { Add-InputSample $Rows 'taskbar.enter' -Details 'target=away' }
      $away = $true
      if ((Get-ActiveTime) -ge $end) { return $current }
      Start-Sleep -Milliseconds 20
      continue
    }
    $reason = if ($Immediate) { Get-ImmediateTargetMismatch $Target $current }
    else { Get-InputTargetMismatch $Target $current }
    if ($reason) { return $current }
    if ($away) {
      Add-InputSample $Rows 'taskbar.exit' -Details 'target=returned'
      $away = $false
    }
    if ($previous.GuiMenuActive -ne $current.GuiMenuActive -or
        $previous.GuiMenuOwnerPresent -ne $current.GuiMenuOwnerPresent -or
        $previous.KeyboardLayout -ne $current.KeyboardLayout -or $previous.CaretPresent -ne $current.CaretPresent) {
      Add-InputSample $Rows 'change' $current
    }
    if ((Get-ActiveTime) -ge $end) { return $current }
    if ($Listener) {
      $edges = $Listener.Read()
      if ($edges) {
        $verified = Get-InputState -Immediate:$Immediate
        $reason = if ($Immediate) { Get-ImmediateTargetMismatch $Target $verified }
        else { Get-InputTargetMismatch $Target $verified }
        if ($reason) { return $verified }
        foreach ($edge in $edges) {
          # Writing a line can block while another shell requests Stop.
          if (!(Test-RecordingActive $Deadline $StopRequest) -or ($IsCancelled -and (& $IsCancelled))) { return }
          if ((Get-ActiveTime) -ge $end) { return $verified }
          $device = if ($edge.Source) { $edge.Source } else { 'unknown' }
          $details = "$($edge.Details) device=$device model=$($edge.Model)"
          Add-InputSample $Rows $edge.Name $current -Time $edge.Utc -Details $details
          $direction = if ($edge.Name -eq 'toggle.down') { '押下' } else { '解放' }
          if (!$Immediate) { Write-Information "Raw Input  $direction  $details" }
        }
      }
    }
    $previous = $current
    Start-Sleep -Milliseconds 20
  }
}

# Report only completed comparisons. Read back the same timestamps as win32.csv.
function Write-LayoutSummary($Rows) {
  if (!$Rows.Count -or 'after' -notin $Rows.event) { return }
  $start = $null
  $previous = $null
  foreach ($row in $Rows) {
    if ($row.event -notin 'before','change','after') { continue }
    $layout = if ($row.details -match '(?:^| )layout=(0x[0-9A-F]{8})(?: |$)') { $Matches[1] } else { '不明' }
    if ($row.event -eq 'before') {
      $start = [DateTimeOffset]::Parse($row.utc)
    } elseif ($row.event -eq 'after') {
      Write-Information "観測終了時の HKL  $layout"
    } elseif ($start -and $layout -ne $previous) {
      $elapsed = [DateTimeOffset]::Parse($row.utc) - $start
      Write-Information "操作前の観測から $($elapsed.TotalMilliseconds) ms 後の HKL  $layout"
    }
    $previous = $layout
  }
}

function Invoke-InputDiagnosis($Capture, $Symptom, $Deadline, $StopRequest, $Delay, [switch] $NoLock, [switch] $TipSnapshot) {
  if ($Symptom -eq 'A') { Initialize-ToggleListener }
  $prompt = "$Delay 秒以内に対象アプリの空の入力欄にカーソルを置いてください。"
  if ($Symptom -eq 'A') { $prompt += ' IME を「A」にしてください。' }
  if (-not (Wait-GuidedSnapshot $Deadline $StopRequest $Delay $prompt)) { return }
  $rows = [Collections.Generic.List[object]]::new()
  try {
    $name = $Capture.Manifest.TargetProcess
    $target = Wait-DiagnosisTarget $rows $name $Deadline $StopRequest
    if (!$target) { return }
    Add-InputSample $rows 'baseline' $target
    $initialMismatch = Get-InputTargetMismatch $target $target
    if ($initialMismatch) {
      Add-InputSample $rows 'target.unavailable' $target -Reason $initialMismatch
      Write-Warning '入力先を確認できません。対象アプリの空の入力欄でやり直してください。'
      return
    }

    $app = if ($name) { $target.Application } else { Get-InputProcessName $target.ForegroundProcessId }
    if (-not (Test-RecordingActive $Deadline $StopRequest)) { return }
    if (!$app) { $app = 'アプリ名不明' }
    Write-Information "比較対象  $app  PID=$($target.ForegroundProcessId) TID=$($target.FocusThreadId) HKL=$($target.KeyboardLayout)"
    $before = if ($NoLock) { Get-InputState } else { Wait-InputReturn $rows $target $Deadline $StopRequest }
    if (-not $before -or -not (Test-RecordingActive $Deadline $StopRequest)) { return }
    $reason = Get-InputTargetMismatch $target $before
    if ($reason) {
      Add-InputSample $rows 'target.unavailable' $before -Reason $reason
      Write-Warning "最初と同じ入力先を確認できません ($reason)。比較を中止します。"
      return
    }
    Write-Information "比較開始時 → 操作前の HKL $($target.KeyboardLayout) → $($before.KeyboardLayout)"
    $token = if ($TipSnapshot -and $Symptom -eq 'A') { Get-Random -Minimum 1 -Maximum ([int]::MaxValue) } else { 0 }
    if (-not (Save-InputBoundary $rows 'before' $before -TipSnapshot:$TipSnapshot -Token $token)) { return }
    if (-not (Test-RecordingActive $Deadline $StopRequest)) { return }

    $after = Watch-InputChanges $rows $before $Symptom $Deadline $StopRequest
    if (-not $after) { return }
    $reason = Get-InputTargetMismatch $target $after
    if ($reason) {
      Add-InputSample $rows 'target.unavailable' $after -Reason $reason
      Write-Warning "入力先が変わったか、確認できなくなったため、比較を中止しました ($reason)。"
      return
    }
    [void](Save-InputBoundary $rows 'after' $after -TipSnapshot:$TipSnapshot -Token $token)
    Write-LayoutSummary $rows
  } finally {
    if ($rows.Count) { $rows | Export-Csv -LiteralPath (Join-Path $Capture.Path 'win32.csv') -Encoding utf8 }
    $sources = @($rows | Where-Object event -Like 'toggle.*' | ForEach-Object {
      $_.details -replace '^.* device=', ''
    } | Sort-Object -Unique)
    if ($rows.Count -and $Symptom -eq 'A' -and $rows.event -contains 'after' -and !$sources.Count) {
      Write-Information 'この操作のキー記録はありません。入力元は不明です。'
    }
    if ($sources.Count -gt 1) { Write-Information '入力元が複数または不明です。同じキーボードで操作したか確認してください。' }
  }
}

function Get-ImmediateTargetMismatch($Target, $State) {
  if (!$State) { return 'ObservationInterrupted' }
  if ($State.SecureFocus) { return 'FocusMissing' }
  return Get-InputTargetMismatch $Target $State
}

function Wait-ImmediateTarget($Options, $IsCancelled) {
  $until = (Get-ActiveTime) + [TimeSpan]::FromSeconds(10).Ticks
  while (!(& $IsCancelled)) {
    $state = Get-InputState -Immediate
    if (!(Get-ImmediateTargetMismatch $state $state) -and !$state.IsTaskbar) {
      if ($Options.Target -eq 'Internal') {
        if ($state.ForegroundProcessId -eq $Options.GuiProcessId -and
            $state.FocusWindow -eq [IntPtr]$Options.EditWindow) { return $state }
      } elseif ($state.ForegroundProcessId -ne $Options.GuiProcessId) { return $state }
    }
    if ((Get-ActiveTime) -ge $until) { return }
    Start-Sleep -Milliseconds 50
  }
}

function Get-ImmediateAnswers($Operation) {
  switch ($Operation) {
    'Toggle' { 'A', 'Hiragana', 'X', 'Other', 'Unknown' }
    'ObserveX' { 'Appeared', 'Absent', 'Unknown' }
    'ClickLeft' { 'Switched', 'NoChange', 'Unknown' }
    'Hover' { 'Shown', 'NotShown', 'Unknown' }
    'ClickRight' { 'Opened', 'NotOpened', 'Unknown' }
  }
}

function Send-ImmediateMessage($Exchange, $Kind, $Trial, $Options, [switch] $NeedsReply, $Reason) {
  $message = [pscustomobject]@{
    Kind = $Kind; NeedsReply = [bool]$NeedsReply; TrialId = $Trial.Id; Operation = $Trial.Operation; Locked = $Trial.Locked
    Target = $Options.Target; Layout = $Options.Layout; Reason = $Reason
    Answers = @(if ($Kind -eq 'Answer') { Get-ImmediateAnswers $Trial.Operation })
  }
  if (!$NeedsReply) { [void](& $Exchange $message); return }
  $reply = & $Exchange $message
  if ($null -eq $reply) { return @{ Action = 'Cancel' } }
  return $reply
}

function Invoke-ImmediateTrial($Path, $Trial, $Target, $Options, $Exchange, $IsCancelled) {
  $rows = [Collections.Generic.List[object]]::new()
  $request = Join-Path $Path 'stop.request'
  $listener = $null
  try {
    Add-InputSample $rows 'baseline' $Target
    $state = if ($Trial.Locked) {
      Wait-InputReturn $rows $Target $null $request {
        param($Kind, $Reason)
        Send-ImmediateMessage $Exchange $Kind $Trial $Options -Reason $Reason
      } $IsCancelled
    } else { Get-InputState -Immediate }
    if (& $IsCancelled) { $Trial.Status = 'Cancelled'; return }
    $reason = if ($Trial.Locked -and !$state) { 'LockNotObserved' }
    else { Get-ImmediateTargetMismatch $Target $state }
    if ($reason) {
      $Trial.MissingReason = $reason
      Add-InputSample $rows 'target.unavailable' $state -Details "reason=$reason"
      Send-ImmediateMessage $Exchange 'TargetUnavailable' $Trial $Options -Reason $reason
      return
    }

    $token = 0
    if ($Trial.Operation -eq 'Toggle') {
      $token = [Random]::Shared.Next(1, [int]::MaxValue)
      Initialize-ToggleListener
      $listener = New-ToggleListener
      try { $listener.Start() }
      catch [InvalidOperationException], [ComponentModel.Win32Exception] {
        $Trial.MissingReason = 'ObservationInterrupted'
        return
      }
    }
    $before = Get-InputState -Immediate
    $reason = Get-ImmediateTargetMismatch $Target $before
    if ($reason) { $Trial.MissingReason = $reason; return }
    $start = [DateTimeOffset]::FromUnixTimeMilliseconds([DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds())
    $beforeReply = Save-InputBoundary $rows 'before' $before -TipSnapshot -Token $token -Quiet
    $reason = Get-ImmediateTargetMismatch $Target (Get-InputState -Immediate)
    if ($reason) { $Trial.MissingReason = $reason; return }
    if (& $IsCancelled) { $Trial.Status = 'Cancelled'; return }
    if ($listener) { $listener.MarkPrompt() }
    Send-ImmediateMessage $Exchange 'Observe' $Trial $Options
    $allowTaskbar = $Trial.Operation -in 'ClickLeft','Hover','ClickRight'
    $after = Read-InputChanges $rows $Target $listener $null $request $IsCancelled -Immediate -AllowTaskbar:$allowTaskbar
    if ($listener) { $listener.Dispose(); $listener = $null }
    if (& $IsCancelled) { $Trial.Status = 'Cancelled'; return }
    $reason = Get-ImmediateTargetMismatch $Target $after
    if ($reason) {
      $Trial.MissingReason = $reason
      Add-InputSample $rows 'target.unavailable' $after -Details "reason=$reason"
      Send-ImmediateMessage $Exchange 'TargetUnavailable' $Trial $Options -Reason $reason
      return
    }
    $afterReply = Save-InputBoundary $rows 'after' $after -TipSnapshot -Token $token -Quiet
    $end = [DateTimeOffset]::FromUnixTimeMilliseconds([DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds() + 1)
    if ($end -le $start) { $Trial.MissingReason = 'ObservationInterrupted'; return }
    $answer = Send-ImmediateMessage $Exchange 'Answer' $Trial $Options -NeedsReply
    switch -CaseSensitive ($answer.Action) {
      'Cancel' { $Trial.Status = 'Cancelled'; return }
      'Skip' { $Trial.Status = 'NotAttempted'; return }
      'Ready' { }
      default { throw '診断結果の応答が正しくありません。' }
    }
    if ($answer.Answer -cnotin @(Get-ImmediateAnswers $Trial.Operation)) {
      throw '診断結果の選択肢が正しくありません。'
    }
    if ($Trial.Operation -eq 'Toggle') {
      if ($answer.Method -cnotin 'US','JIS','Unknown') { throw '切り替え操作の選択肢が正しくありません。' }
      $Trial.Method = $answer.Method
    }
    $Trial.Answer = $answer.Answer
    $Trial.StartUtc = $start
    $Trial.EndUtc = $end
    $Trial.ProcessId = $Target.ForegroundProcessId
    $Trial.ThreadId = $Target.FocusThreadId
    if (!$beforeReply -or !$afterReply) { $Trial.MissingReason = 'TipNoReply' }
    $Trial.Status = 'Recorded'
  } finally {
    try { if ($listener) { $listener.Dispose() } }
    finally {
      $folder = Join-Path $Path "trial-$($Trial.Id)"
      [void][IO.Directory]::CreateDirectory($folder)
      $rows | Export-Csv -LiteralPath (Join-Path $folder 'win32.csv') -Encoding utf8
    }
  }
}

function Invoke-ImmediateDiagnosis($Path, $Options, [scriptblock] $Exchange, [scriptblock] $IsCancelled) {
  if (!$Exchange -or !$IsCancelled -or $Options.Target -cnotin 'Internal','External' -or
      $Options.Keyboard -cnotin 'Internal','External','Unknown' -or $Options.Layout -cnotin 'US','JIS','Unknown' -or
      !$Options.Operations.Count -or $Options.GuiProcessId -le 0 -or
      ($Options.Target -eq 'Internal' -and $Options.EditWindow -le 0)) { throw '診断設定が正しくありません。' }
  $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
  foreach ($operation in $Options.Operations) {
    if ($operation -cnotin 'Toggle','ObserveX','ClickLeft','Hover','ClickRight' -or !$seen.Add($operation)) {
      throw '選択した診断項目が正しくありません。'
    }
  }
  Initialize-SnapshotQuery
  $trials = [Collections.Generic.List[object]]::new()
  $cancelled = $false
  foreach ($operation in $Options.Operations) {
    $target = $null
    $locked = $false
    $pairId = 0
    :trialsForOperation while ($true) {
      $id = $trials.Count + 1
      if (!$locked) { $pairId = $id }
      $trial = @{ Id = $id; PairId = $pairId; Operation = $operation; Locked = $locked; Status = 'NotAttempted' }
      $trials.Add($trial)
      if (!$cancelled -and (& $IsCancelled)) { $trial.Status = 'Cancelled' }
      if (!$cancelled -and $trial.Status -ne 'Cancelled') {
        $prepare = Send-ImmediateMessage $Exchange 'Prepare' $trial $Options -NeedsReply
        switch -CaseSensitive ($prepare.Action) {
          'Cancel' { $trial.Status = 'Cancelled' }
          'Skip' { }
          'Ready' {
            Send-ImmediateMessage $Exchange 'AwaitTarget' $trial $Options
            $selected = Wait-ImmediateTarget $Options $IsCancelled
            if (!$selected) {
              if (& $IsCancelled) { $trial.Status = 'Cancelled' }
              else {
                $trial.Status = 'Unavailable'
                $trial.MissingReason = 'TargetUnavailable'
                Send-ImmediateMessage $Exchange 'TargetUnavailable' $trial $Options -Reason $trial.MissingReason
              }
            } elseif ($locked -and (Get-ImmediateTargetMismatch $target $selected)) {
              $trial.Status = 'Unavailable'
              $trial.MissingReason = Get-ImmediateTargetMismatch $target $selected
              Send-ImmediateMessage $Exchange 'TargetUnavailable' $trial $Options -Reason $trial.MissingReason
              $locked = $false
              continue trialsForOperation
            } else {
              if (!$locked) { $target = $selected }
              $trial.Status = 'Unavailable'
              Invoke-ImmediateTrial $Path $trial $target $Options $Exchange $IsCancelled
            }
          }
          default { throw '診断の準備応答が正しくありません。' }
        }
      }
      if ($trial.Status -eq 'Unavailable') {
        $retry = Send-ImmediateMessage $Exchange 'Retry' $trial $Options -NeedsReply -Reason $trial.MissingReason
        if ($retry.Action -ceq 'Retry') { continue }
        if ($retry.Action -ceq 'Cancel') { $cancelled = $true }
        elseif ($retry.Action -cne 'Skip') { throw '診断の再試行応答が正しくありません。' }
      }
      $cancelled = $cancelled -or $trial.Status -eq 'Cancelled'
      if ($locked) { break }
      $locked = $true
      if ($trial.Status -ne 'Recorded') {
        $trials.Add(@{ Id = $trials.Count + 1; PairId = $pairId; Operation = $operation; Locked = $true; Status = 'NotAttempted' })
        break
      }
    }
  }
  return [pscustomobject]@{
    Keyboard = $Options.Keyboard; Layout = $Options.Layout; Target = $Options.Target; Encrypt = [bool]$Options.Encrypt
    TraceComplete = $false; Trials = $trials.ToArray()
  }
}

function Invoke-Recording([int] $Minutes, [switch] $SnapshotsOnly, [switch] $Guided, [switch] $FocusSafe, [string] $Symptom, [switch] $NoLock,
    [switch] $KeepFiles, [switch] $Encrypt, [string] $TargetProcess, [string] $Keyboard = 'Unknown', [string] $HardwareLayout = 'Unknown',
    [int] $SnapshotDelay = 5, [switch] $Watch, [switch] $WatchImeX, [switch] $RequireEtw, [switch] $TipSnapshot) {
  Initialize-SnapshotQuery
  $lock = Get-CaptureLock
  if ($null -eq $lock) { throw '別の記録が進行中です。-Action Status で確認し、終了する場合は -Action Stop を実行してください。' }
  $focusSafeListener = $null
  $capture = $null
  try {
    $previous = Get-CurrentCapture
    if ($previous -and -not (Test-CaptureComplete $previous)) {
      Complete-Capture $previous
    }

    if ($Watch) {
      $focusSafeListener = Register-CaptureHotkeyListener @(9, 11)
    } elseif ($WatchImeX) {
      $focusSafeListener = Register-CaptureHotkeyListener @(8, 9, 11)
    } elseif ($FocusSafe) {
      $focusSafeListener = Register-CaptureHotkeyListener
    }
    $id = [Guid]::NewGuid().ToString('N')
    $path = Initialize-CaptureFolder 'capture' $id
    $name = Split-Path -Leaf $path
    $startedAt = [DateTimeOffset]::UtcNow
    $manifest = [ordered]@{
      Bundle = -not $KeepFiles
      Encrypt = [bool] $Encrypt
      Session = "Mozkey472-$id"
      RecordingStartUtc = $startedAt.ToString('o')
      RecordingStartJst = Format-JstTimestamp $startedAt
      ActiveMinutes = if ($Minutes -gt 0) { $Minutes }
      WindowsSessionId = (Get-Process -Id $PID).SessionId
      SnapshotsOnlyRequested = [bool] $SnapshotsOnly
      FocusSafeRequested = $FocusSafe -or $Watch -or $WatchImeX
    }
    if ($TipSnapshot) { $manifest['TipSnapshotRequested'] = $true }
    if ($Symptom) {
      $manifest['Symptom'] = $Symptom
      $manifest['TargetProcess'] = $TargetProcess
      $manifest['KeyboardRequested'] = $Keyboard
      $manifest['HardwareLayoutRequested'] = $HardwareLayout
      if ($TargetProcess) { Write-Information "指定したアプリ  $TargetProcess" }
      Write-Information "症状=$Symptom キーボード(申告)=$Keyboard Windows配列(申告)=$HardwareLayout ロック=$(-not $NoLock) 内部状態=$([bool]$TipSnapshot)"
      $manifest['NoLock'] = [bool]$NoLock
    }
    Write-JsonFile (Join-Path $path 'capture.json') $manifest
    Write-TextFileAtomically $currentFile $name
    $capture = [pscustomobject]@{ Path = $path; Manifest = [pscustomobject]$manifest }

    if ($SnapshotsOnly) {
      Write-Information '入力先の状態だけを記録します。'
    } else {
      Open-EtwSession $capture
    }

    $deadline = if ($Minutes -gt 0) { (Get-ActiveTime) + [uint64] [TimeSpan]::FromMinutes($Minutes).Ticks }
    $request = Join-Path $path 'stop.request'
    if ($Symptom) {
      Invoke-InputDiagnosis $capture $Symptom $deadline $request $SnapshotDelay -NoLock:$NoLock -TipSnapshot:$TipSnapshot
    } elseif ($Watch) {
      Invoke-SymptomRecording $capture $focusSafeListener $deadline $request
    } elseif ($FocusSafe -or $WatchImeX) {
      Invoke-FocusSafeRecording $capture $focusSafeListener $deadline $request -ImeX:$WatchImeX -TipSnapshot:$TipSnapshot
    } elseif ($Guided) {
      Invoke-GuidedRecording $capture $deadline $request $SnapshotDelay
    } else {
      while (Test-RecordingActive $deadline $request) {
        Start-Sleep -Milliseconds 750
      }
    }
  } finally {
    try {
      try {
        if ($null -ne $focusSafeListener) { $focusSafeListener.Dispose() }
      } catch [TimeoutException], [ComponentModel.Win32Exception] {
        Write-Warning ($_.Exception.GetBaseException().Message)
      } finally {
        if ($null -ne $capture) { Complete-Capture $capture }
      }
    } finally {
      $lock.Dispose()
    }
  }
  Write-Information '記録を終了しました。'
  Write-Output $path
}

function Get-ImmediateReproduction($Trials) {
  $confirmed = 0
  foreach ($trial in $Trials) {
    if ($trial.Status -cne 'Recorded') { continue }
    if ($trial.Answer -cin 'A','X','Appeared','NoChange','NotShown','NotOpened') { return 'Reproduced' }
    if ($trial.Answer -cin 'Hiragana','Absent','Switched','Shown','Opened') { $confirmed++ }
  }
  if ($confirmed -gt 0 -and $confirmed -eq $Trials.Count) { return 'NotReproduced' }
  return 'Unknown'
}

function Write-ImmediateWorkerLine([IO.TextWriter] $Writer, [string[]] $Fields) {
  $Writer.WriteLine(($Fields -join "`t"))
  $Writer.Flush()
}

function Invoke-ImmediateWorker([IO.TextReader] $Reader, [IO.TextWriter] $Writer) {
  $parent = $null
  try {
    $requested = $Reader.ReadLine()
    $configuration = $Reader.ReadLine() -split "`t"
    [int] $guiProcess = 0
    [long] $editWindow = 0
    if (!$requested -or $configuration.Count -ne 7 -or $configuration[3] -cnotin '0','1' -or
        ![int]::TryParse($configuration[4], [ref]$guiProcess) -or $guiProcess -le 0 -or
        ![long]::TryParse($configuration[5], [ref]$editWindow) -or $editWindow -lt 0) { throw 'Invalid worker configuration.' }
    $path = [IO.Path]::GetFullPath($requested)
    if (![string]::Equals([IO.Path]::GetDirectoryName($path), [IO.Path]::GetFullPath($captureRoot), [StringComparison]::OrdinalIgnoreCase) -or
        [IO.Path]::GetFileName($path) -cnotmatch '^capture-\d{8}-\d{6}-[a-f0-9]{32}$') { throw 'Invalid worker capture folder.' }
    $folder = Get-Item -LiteralPath $path -Force
    if (!$folder.PSIsContainer -or ($folder.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
      throw 'Invalid worker capture folder.'
    }
    $options = @{
      Keyboard = $configuration[0]; Layout = $configuration[1]; Target = $configuration[2]
      Encrypt = $configuration[3] -ceq '1'; GuiProcessId = $guiProcess; EditWindow = $editWindow
      Operations = @($configuration[6] -split ',')
    }
    $parent = [Diagnostics.Process]::GetProcessById($guiProcess)
    [void]$parent.Handle
    $cancel = Join-Path $path 'stop.request'
    $diagnosis = Invoke-ImmediateDiagnosis -Path $path -Options $options -IsCancelled {
      $parent.HasExited -or [IO.File]::Exists($cancel)
    } -Exchange {
      param($Message)
      Write-ImmediateWorkerLine $Writer @('msg', $Message.Kind, $Message.Operation, [int]$Message.Locked,
        $Message.Layout, [int]$Message.NeedsReply, $Message.Reason)
      if (!$Message.NeedsReply) { return }
      $text = $Reader.ReadLine()
      if ($null -eq $text) { return @{ Action = 'Cancel' } }
      $fields = $text -split "`t"
      if ($fields.Count -gt 3) { throw 'Invalid worker reply.' }
      return @{ Action = $fields[0]; Answer = ($fields | Select-Object -Skip 1 -First 1); Method = ($fields | Select-Object -Skip 2 -First 1) }
    }

    Write-ImmediateWorkerLine $Writer 'stop'
    $stopped = $Reader.ReadLine() -split "`t"
    if ($stopped.Count -ne 2 -or $stopped[0] -cne 'Stopped' -or $stopped[1] -cnotin '0','1') {
      Write-ImmediateWorkerLine $Writer 'unsaved'
      return
    }
    $decoded = $null
    try { $decoded = Export-Trace $path 3>$null 6>$null } catch { }
    $result = [ordered]@{}
    foreach ($property in $diagnosis.PSObject.Properties) { $result[$property.Name] = $property.Value }
    $result['TraceComplete'] = [bool]$decoded -and $stopped[1] -ceq '0'

    $passwordRequest = @{ Cancelled = $false }
    $readPassword = {
      $Writer.WriteLine('password')
      $Writer.Flush()
      $first = $Reader.ReadLine()
      if ($null -eq $first -or $first -ceq 'Cancel') {
        $passwordRequest.Cancelled = $true
        throw 'Password entry cancelled.'
      }
      $second = $Reader.ReadLine()
      if ($null -eq $second) { $passwordRequest.Cancelled = $true }
      if ($first.Length -lt 12 -or ![string]::Equals($first, $second, [StringComparison]::Ordinal)) {
        throw 'Invalid ZIP password.'
      }
      return $first
    }.GetNewClosure()
    do {
      try { $saved = Save-ImmediateDiagnosis $path $result -ReadPassword $readPassword }
      catch {
        if (!$passwordRequest.Cancelled) {
          Write-ImmediateWorkerLine $Writer 'saveFailed'
          if ($Reader.ReadLine() -ceq 'Retry') { continue }
        }
        Write-ImmediateWorkerLine $Writer 'unsaved'
        return
      }
      $counts = @('mozkey','windowsTsf','windowsTsfUi' | ForEach-Object {
        $name = $_
        $observations = @($saved.Report.trials | Where-Object { $_['events'] })
        if (!$observations.Count) { '?' }
        else { ($observations | ForEach-Object { $_['events'][$name] } | Measure-Object -Sum).Sum }
      })
      $reproduction = Get-ImmediateReproduction $diagnosis.Trials
      Write-ImmediateWorkerLine $Writer (@('saved', [int]$saved.Report.traceComplete) + $counts + $reproduction)
      return
    } while ($true)
  } catch {
    try { Write-ImmediateWorkerLine $Writer 'failed' } catch [IO.IOException] { }
  } finally {
    if ($parent) { $parent.Dispose() }
  }
}

if (Get-Variable -Name immediateWorker -ValueOnly -ErrorAction Ignore) {
  [Console]::InputEncoding = $utf8
  [Console]::OutputEncoding = $utf8
  Invoke-ImmediateWorker ([Console]::In) ([Console]::Out)
  return
}

if ($PSBoundParameters.ContainsKey('AnalyzeZip')) {
  $compare = $PSBoundParameters.ContainsKey('RecoveryZip')
  if (!$AnalyzeZip -or ($compare -and !$RecoveryZip) -or $PSBoundParameters.Count -ne (1 + [int]$compare)) {
    throw '-AnalyzeZip に併用できるのは #545 適用版の -RecoveryZip だけです。'
  }
  try {
    $report = Read-ImmediateReport $AnalyzeZip
    if ($compare) { $report = Compare-FocusRecovery $report (Read-ImmediateReport $RecoveryZip) }
    $report | ConvertTo-Json -Depth 8
  }
  catch { throw '即時診断 ZIP を解析できません。形式、暗号化、記録の重複や破損を確認してください。' }
  return
}

if ($Action -eq 'Compare') {
  if (!$FailureZip -or !$RecoveryZip -or $PSBoundParameters.Count -ne 3) {
    throw 'Compare には -FailureZip と -RecoveryZip だけを指定してください。'
  }
  Compare-ResidentReports $FailureZip $RecoveryZip
  return
}
if ($PSBoundParameters.ContainsKey('FailureZip') -or $PSBoundParameters.ContainsKey('RecoveryZip')) {
  throw 'ZIP の指定には -Action Compare が必要です。'
}
if ($PSBoundParameters.ContainsKey('TargetProcess')) {
  $TargetProcess = $TargetProcess.Trim() -replace '\.exe$', ''
  if ($Action -ne 'Diagnose' -or !$TargetProcess -or $TargetProcess -match '[\\/:*?"<>|\x00-\x1F]') {
    throw '-TargetProcess には診断対象のプロセス名だけを指定してください。-Action Diagnose 専用です。'
  }
}
if ($PSBoundParameters.ContainsKey('ProtectZip')) {
  if ($PSBoundParameters.Count -ne 1) { throw '-ProtectZip は単独で指定してください。' }
  Protect-DiagnosticZip $ProtectZip
  return
}
if ($Encrypt -and ($KeepFiles -or $Action -notin 'Diagnose','Watch','WatchImeX','Record','Guided','Snapshot')) {
  throw '-Encrypt は記録時に指定してください。-KeepFiles とは併用できません。'
}
if ($Action -ne 'Diagnose' -and ($PSBoundParameters.ContainsKey('Keyboard') -or $PSBoundParameters.ContainsKey('HardwareLayout'))) {
  throw '-Keyboard と -HardwareLayout は -Action Diagnose で使えます。'
}
if ($Action -ne 'Diagnose' -and ($Symptom -or $NoLock)) {
  throw '-Symptom と -NoLock は -Action Diagnose で使えます。'
}
if ($Action -eq 'Diagnose' -and ($SnapshotsOnly -or $DelaySeconds -eq 0)) {
  throw '診断では -SnapshotsOnly を外し、-DelaySeconds に1から30までの秒数を指定してください。'
}
if ($RequireEtw -and ($SnapshotsOnly -or $Action -notin @('Diagnose', 'Record', 'Watch', 'WatchImeX'))) {
  throw '-RequireEtw は Diagnose、Record、Watch、WatchImeX で使えます。-SnapshotsOnly とは同時に指定できません。'
}
if ($TipSnapshot -and $Action -ne 'Diagnose' -and ($Action -ne 'Record' -or -not $FocusSafe -or -not $RequireEtw)) {
  throw '-TipSnapshot は Diagnose または Record -FocusSafe -RequireEtw で使えます。'
}
if ($FocusSafe -and $Action -ne 'Record') {
  throw '-FocusSafe は -Action Record と一緒に指定してください。'
}
if (($FocusSafe -or $Action -in @('Diagnose', 'Watch', 'WatchImeX')) -and $ObservedAt) {
  throw '操作時刻を指定するには、-Action Mark と -ObservedAt を使ってください。'
}
[void][IO.Directory]::CreateDirectory($captureRoot)
switch ($Action) {
  'Diagnose' {
    if (-not $Symptom) {
      switch (Read-DiagnosisChoice) {
        '1' { $Symptom = 'A' }
        '1E' { $Symptom = 'A'; $Keyboard = 'External' }
        '1I' { $Symptom = 'A'; $Keyboard = 'Internal' }
        '2' { $Symptom = 'X' }
        'q' { return }
      }
    }
    Invoke-Recording -Encrypt:$Encrypt -KeepFiles:$KeepFiles -Minutes $Minutes -TargetProcess $TargetProcess -Keyboard $Keyboard -HardwareLayout $HardwareLayout -Symptom $Symptom -SnapshotDelay $DelaySeconds -NoLock:$NoLock `
      -TipSnapshot:$TipSnapshot -RequireEtw:($RequireEtw -or $TipSnapshot)
  }
  'Record' {
    Invoke-Recording -Encrypt:$Encrypt -KeepFiles:$KeepFiles -Minutes $Minutes -SnapshotsOnly:$SnapshotsOnly -FocusSafe:$FocusSafe -RequireEtw:$RequireEtw -TipSnapshot:$TipSnapshot
  }
  { $_ -in @('Watch', 'WatchImeX') } {
    $limit = if ($PSBoundParameters.ContainsKey('Minutes')) { $Minutes } else { 0 }
    Invoke-Recording -Encrypt:$Encrypt -KeepFiles:$KeepFiles -Minutes $limit -SnapshotsOnly:$SnapshotsOnly -Watch:($Action -eq 'Watch') `
      -WatchImeX:($Action -eq 'WatchImeX') -RequireEtw:$RequireEtw
  }
  'Guided' {
    if ([Console]::IsInputRedirected) { throw 'Guided はキー入力できる PowerShell で実行してください。無人で記録する場合は -Action Record を使ってください。' }
    if ($ObservedAt) { throw '操作時刻を指定するには、-Action Mark と -ObservedAt を使ってください。' }
    Invoke-Recording -Encrypt:$Encrypt -KeepFiles:$KeepFiles -Minutes $Minutes -SnapshotsOnly:$SnapshotsOnly -Guided -SnapshotDelay $DelaySeconds
  }
  'Snapshot' {
    $path = Initialize-CaptureFolder 'snapshot'
    $file = Write-CaptureObservation $path $Step $Result $DelaySeconds -Standalone -ObservedAt $ObservedAt
    if ($KeepFiles) { return $file }
    Compress-Capture $path -Snapshot $file -Encrypt:$Encrypt
  }
  'Mark' {
    $capture = Get-CurrentCapture
    if (-not $capture -or (Test-CaptureComplete $capture)) {
      throw '記録は実行されていません。-Action Record で開始するか、-Action Snapshot で状態を保存してください。'
    }
    Write-CaptureObservation $capture.Path $Step $Result $DelaySeconds -ObservedAt $ObservedAt
  }
  'Stop' {
    $lock = Get-CaptureLock
    try {
      $capture = Get-CurrentCapture
      if (-not $capture) { throw '停止する記録がありません。' }
      if (-not (Test-CaptureComplete $capture)) {
        if ($null -eq $lock) {
          [IO.File]::WriteAllText((Join-Path $capture.Path 'stop.request'), [DateTimeOffset]::UtcNow.ToString('o'), $utf8)
          Write-Information '停止を要求しました。最初の PowerShell に "記録を終了しました" と表示されるまで待ってください。'
        } else {
          Complete-Capture $capture
        }
      } elseif ($lock -and ![IO.File]::Exists((Join-Path $capture.Path 'diagnostics.zip'))) {
        # ETW has stopped. Never run the controller or decoder twice.
        Save-CaptureBundle $capture
      }
    } finally {
      if ($null -ne $lock) { $lock.Dispose() }
    }
    Write-Output $capture.Path
  }
  'Status' {
    $capture = Get-CurrentCapture
    if (-not $capture) { Write-Output '記録はまだ始まっていません。'; break }
    if (Test-CaptureComplete $capture) {
      if ((Test-BundleRequested $capture.Manifest) -and ![IO.File]::Exists((Join-Path $capture.Path 'diagnostics.zip'))) {
        Write-Information '記録は停止しました。ZIP の保存中か、保存に失敗しています。失敗した場合は -Action Stop で再保存してください。'
      } else {
        Write-Information '記録は終了しています。'
      }
    } else {
      Write-Information '記録の終了を確認できません。中断した場合は -Action Stop を実行してください。'
    }
    Write-Output $capture.Path
  }
}
