#Requires -Version 7.0

[CmdletBinding()]
param(
  [ValidateSet('Diagnose', 'Record', 'Watch', 'WatchImeX', 'Guided', 'Mark', 'Snapshot', 'Stop', 'Status')]
  [string] $Action = 'Diagnose',

  [ValidateRange(1, 240)]
  [int] $Minutes = 20,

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
  [int] $DelaySeconds = 5
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$InformationPreference = 'Continue'
$captureRoot = Join-Path $PSScriptRoot 'captures'
$currentFile = Join-Path $captureRoot 'current.txt'
$controller = Join-Path $PSScriptRoot 'MozkeyTraceControl.exe'
$decoder = Join-Path $PSScriptRoot 'Decode-MozkeyTrace.exe'
$interopRoot = Join-Path $PSScriptRoot 'interop'
$utf8 = [System.Text.UTF8Encoding]::new($false)

function Initialize-SnapshotQuery {
  if ('Mozkey472Snapshot' -as [type]) { return }
  Add-Type -LiteralPath (Join-Path $interopRoot 'Mozkey472Snapshot.cs')
}

function Register-CaptureHotkeyListener([int[]] $Numbers = @(8, 9, 10, 11)) {
  if (-not ('Mozkey472FocusSafeKeys' -as [type])) {
    Add-Type -LiteralPath (Join-Path $interopRoot 'Mozkey472FocusSafeKeys.cs')
  }
  return [Mozkey472FocusSafeKeys]::new($Numbers)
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

function Initialize-CaptureFolder($Prefix, $Id = [Guid]::NewGuid().ToString('N')) {
  $stamp = [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss')
  $path = Join-Path $captureRoot "$Prefix-$stamp-$id"
  [void][IO.Directory]::CreateDirectory($path)
  return $path
}

function Get-CurrentCapture {
  if (-not (Test-Path -LiteralPath $currentFile -PathType Leaf)) { return }
  $name = [IO.File]::ReadAllText($currentFile).Trim()
  if ($name -notmatch '^capture-\d{8}-\d{6}-(?<id>[a-f0-9]{32})$') {
    throw 'captures\current.txt に書かれた保存先フォルダーの名前が正しくありません。'
  }

  $path = Join-Path $captureRoot $name
  $manifestPath = Join-Path $path 'capture.json'
  if (-not (Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
    throw '保存先に capture.json が見つかりません。'
  }
  $manifest = [IO.File]::ReadAllText($manifestPath) | ConvertFrom-Json
  if ($manifest.Session -ne ('Mozkey472-' + $Matches.id)) {
    throw 'capture.json の ETW セッション名が保存先フォルダーの名前と一致しません。'
  }
  return [pscustomobject]@{ Path = $path; Manifest = $manifest }
}

function Get-ActiveTime {
  [uint64] $ticks = 0
  if (-not [Mozkey472Snapshot]::QueryUnbiasedInterruptTime([ref] $ticks)) {
    throw 'Windows の稼働時間を取得できませんでした。'
  }
  return $ticks
}

function Get-ForegroundSnapshot($WaitSeconds, [switch] $TipSnapshot) {
  Initialize-SnapshotQuery
  if ($WaitSeconds -gt 0) {
    Write-Information "対象の入力欄に戻ってください。$WaitSeconds 秒後に入力欄の状態を記録します。"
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
  [uint32] $focusProcess = 0
  if ($guiRead -and $gui.Focus -ne [IntPtr]::Zero) {
    $focusThread = [Mozkey472Snapshot]::GetWindowThreadProcessId($gui.Focus, [ref] $focusProcess)
  }
  $stableForeground = $window -ne [IntPtr]::Zero -and
    $window -eq [Mozkey472Snapshot]::GetForegroundWindow()
  $tipSnapshotStatus = $null
  $tipSnapshotUtc = $null
  if ($TipSnapshot) {
    if (-not $stableForeground) {
      $tipSnapshotStatus = 'ForegroundChanged'
    } elseif (-not $focusThread -or $focusProcess -ne $processId) {
      $tipSnapshotStatus = 'FocusUnavailable'
    } else {
      $tipSnapshotUtc = [DateTimeOffset]::UtcNow.ToString('o')
      $tipSnapshotStatus = [Mozkey472Snapshot]::RequestTipSnapshot($window, $focusProcess, $focusThread)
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

  $focusPresent = $null
  $caretPresent = $null
  if ($guiRead) {
    $focusPresent = $gui.Focus -ne [IntPtr]::Zero
    $caretPresent = $gui.Caret -ne [IntPtr]::Zero
  }

  $snapshot = [ordered]@{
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
    GuiMenuActive = if ($guiRead) { $gui.IsMenuActive }
    GuiMenuOwnerPresent = if ($guiRead) { $gui.MenuOwner -ne [IntPtr]::Zero }
    MozkeyTipLoaded = $mozkeyTipLoaded
    InputServices = $inputServices
    PowerLogStatus = $powerLog
    PowerEvents = $powerEvents
  }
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
    [switch] $TipSnapshot, [switch] $AsObservation) {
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
  if ($AsObservation) { return $observation }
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

  $csvPath = Join-Path $Path 'events.csv'
  $decoded = "$csvPath.decoded.tmp"
  $pending = "$csvPath.tmp"
  $reportPath = Join-Path $Path 'decoder.txt'
  try {
    # Use an OS process so stderr does not become PowerShell terminating errors.
    $process = Start-Process -FilePath $decoder -ArgumentList ('"{0}"' -f $raw) -WindowStyle Hidden `
      -RedirectStandardOutput $decoded -RedirectStandardError $reportPath -PassThru -Wait
    if ($process.ExitCode -ne 0) {
      Write-Warning "ETL を変換できませんでした（終了コード $($process.ExitCode)）。events.etl は残っています。$reportPath を確認してください。"
      return
    }
    Write-TraceCsvWithJst $decoded $pending
    Move-Item -LiteralPath $pending -Destination $csvPath -Force
    Write-Output $csvPath
  } finally {
    Remove-Item -LiteralPath $decoded, $pending -ErrorAction SilentlyContinue
  }
}

function Open-EtwSession($Capture, [switch] $Required) {
  if (-not (Test-Path -LiteralPath $controller -PathType Leaf)) {
    if ($Required) { throw 'ETW の開始に必要な MozkeyTraceControl.exe が見つかりません。' }
    Write-Warning 'MozkeyTraceControl.exe が見つかりません。入力先の状態だけを記録します。'
    return
  }

  $path = $Capture.Path
  $session = $Capture.Manifest.Session
  [IO.File]::WriteAllText((Join-Path $path 'etw-starting.txt'), $session, $utf8)
  $startOutput = & $controller start $session (Join-Path $path 'events.etl')
  $startCode = $LASTEXITCODE
  $startOutput | Set-Content -LiteralPath (Join-Path $path 'etw-start.txt') -Encoding ASCII
  if ($startCode -ne 0) {
    if ($Required) {
      $message = "ETW を開始できませんでした (コード $startCode)。etw-start.txt を確認してください。"
      if ($startCode -eq 5) { $message += ' 管理者として開いた PowerShell でやり直してください。' }
      throw $message
    }
    Write-Warning "ETW を開始できませんでした（状態コード $startCode）。操作結果とスナップショットは記録します。ETW の詳細は etw-start.txt を確認してください。"
    if ($startCode -eq 5) {
      Write-Warning 'ETW が必要な場合は、いったん記録を止め、管理者として開いた PowerShell でやり直してください。'
    }
    return
  }

  if ($Required -and $startOutput -notcontains 'mozkey_enable=0') {
    $mozkeyStatus = $startOutput -like 'mozkey_enable=*'
    throw "ETW の Mozkey プロバイダーを有効にできませんでした。$mozkeyStatus を etw-start.txt で確認してください。"
  }

  $unconfirmed = @('mozkey_enable', 'windows_tsf_enable', 'windows_tsf_ui_enable' |
    Where-Object { $startOutput -notcontains "$_=0" })
  if ($unconfirmed.Count -gt 0) {
    Write-Warning "一部の ETW プロバイダーを有効にできませんでした（$($unconfirmed -join ', ')）。取れたイベントは保存します。詳細は etw-start.txt を確認してください。"
  } else {
    Write-Information 'ETW を開始しました。'
  }
}

function Close-EtwSession($Capture) {
  $log = Join-Path $Capture.Path 'etw-stop.txt'
  if ([IO.File]::Exists($log) -and [IO.File]::ReadAllLines($log) -contains 'control_status=0') {
    return
  }
  if (-not (Test-Path -LiteralPath $controller -PathType Leaf)) {
    throw 'MozkeyTraceControl.exe を元のフォルダーに戻し、-Action Stop で記録を止めてください。'
  }
  $stopOutput = & $controller stop $Capture.Manifest.Session
  $stopCode = $LASTEXITCODE
  $stopOutput | Set-Content -LiteralPath $log -Encoding ASCII
  # ERROR_MORE_DATA and ERROR_WMI_INSTANCE_NOT_FOUND both leave the session stopped.
  if ($stopCode -eq 234 -or $stopCode -eq 4201) {
    if (Test-Path -LiteralPath (Join-Path $Capture.Path 'events.etl') -PathType Leaf) {
      Write-Warning "ETW は停止しました。終了時の欠落件数は取得できませんでした（状態コード $stopCode）。変換後の decoder.txt を確認してください。"
    }
  } elseif ($stopCode -ne 0) {
    throw "ETW を停止できませんでした（状態コード $stopCode）。記録を始めたユーザーで管理者 PowerShell を開き、-Action Stop を実行してください。"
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
    Close-EtwSession $Capture
  }

  try { Export-Trace $Capture.Path }
  catch { Write-Warning "ETL を変換できませんでした。events.etl は残っています。`n$($_.Exception.Message)" }
  [IO.File]::WriteAllText((Join-Path $Capture.Path 'complete.txt'), [DateTimeOffset]::UtcNow.ToString('o'), $utf8)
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

function Read-DiagnosisChoice {
  if ([Console]::IsInputRedirected) {
    throw '症状を選ぶには、キー入力できる PowerShell で実行してください。'
  }

  do {
    $choice = Read-Host '1、2、Q のいずれかを入力して Enter を押してください'
    if ($null -eq $choice) { return 'q' }
    $choice = $choice.Trim()
  } until ($choice -in @('1', '2', 'q'))
  return $choice
}

function Select-DiagnosisAction {
  Write-Information @'
いま起きている症状は？
  1  IME が「A」から「あ」に切り替わらない
  2  入力欄にカーソルがあるのに、IME に「×」が出る
  Q  終了
'@
  switch (Read-DiagnosisChoice) {
    'q' { return }
    '2' { return 'WatchImeX' }
  }

  Write-Information @'
どちらの方法で記録しますか？
  1  症状が出たときの入力先を記録する
     通常版の Mozkey や付属の DLL をお使いの方はこちらを選んでください。
  2  切り替え操作の前後で Mozkey の内部状態を比べる
     内部状態の取得に対応した診断 DLL と管理者権限が必要です。
     対象アプリとこの画面を並べてから選んでください。
  Q  終了
'@
  switch (Read-DiagnosisChoice) {
    '1' { return 'Watch' }
    '2' { return 'Record' }
  }
}

function Wait-ForegroundSnapshot($Deadline, $StopRequest, $Seconds,
    [string] $Prompt = "対象の入力欄に戻ってください。$Seconds 秒後に入力欄の状態を記録します。") {
  if ($Seconds -gt 0) {
    Write-Information $Prompt
    $snapshotAt = (Get-ActiveTime) + [uint64] [TimeSpan]::FromSeconds($Seconds).Ticks
    while ((Get-ActiveTime) -lt $snapshotAt -and (Test-RecordingActive $Deadline $StopRequest)) {
      Start-Sleep -Milliseconds 100
    }
  }
  return Test-RecordingActive $Deadline $StopRequest
}

function Invoke-TimedTipSnapshot($Capture, $Deadline, $StopRequest, $Step, $Seconds, $Prompt) {
  $markerUtc = [DateTimeOffset]::UtcNow
  if (-not (Test-RecordingActive $Deadline $StopRequest) -or
      -not (Wait-ForegroundSnapshot $Deadline $StopRequest $Seconds -Prompt $Prompt)) {
    Write-Warning '途中で記録が終了しました。最初からやり直してください。'
    return
  }
  return Write-CaptureObservation $Capture.Path $Step 'Observed' 0 -MarkerUtc $markerUtc -TipSnapshot -AsObservation
}

function Invoke-TimedTipRecording($Capture, $Deadline, $StopRequest, $BeforeSeconds) {
  $before = Invoke-TimedTipSnapshot $Capture $Deadline $StopRequest 'unlock-before' $BeforeSeconds @"
[1/2] $BeforeSeconds 秒後に、切り替え前の状態を記録します。
空の入力欄にカーソルを置き、IME を「A」にしてください。
ロック解除後の症状を調べる場合は、この時間内に Win+L でロックして解除してください。
次の案内が出るまで、入力欄を移動せずに待ってください。解除後はキーもマウスも操作しないでください。
"@
  if ($null -eq $before) { return }
  if ($before.TipSnapshotStatus -ne 'Acknowledged') {
    Write-Warning '操作前の状態を取得できませんでした。入力欄と診断 DLL を確認して、もう一度実行してください。'
    return
  }

  $after = Invoke-TimedTipSnapshot $Capture $Deadline $StopRequest 'unlock-after-alt' 10 @'
[2/2] 同じ入力欄で、左 Alt+バッククォートを1回だけ押してください。
IME の表示と操作時刻を紙か別の端末に控えてください。
10 秒後に自動で記録するまで、同じ入力欄で待ってください。
'@
  if ($null -eq $after) { return }
  if ($after.TipSnapshotStatus -ne 'Acknowledged') {
    Write-Warning '操作後の状態を取得できず、比較できません。操作前の記録は残ります。'
    return
  }
  if ($before.ForegroundProcessId -ne $after.ForegroundProcessId -or $before.FocusThreadId -ne $after.FocusThreadId) {
    Write-Warning '操作の前後で入力先が変わったため、比較できません。同じ入力欄でもう一度実行してください。'
    return
  }
  Write-Information '保存が終わったら、events.csv に操作前と操作後の tip.focus.snapshot があるか確認してください。'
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
      Write-CaptureObservation $Capture.Path "$phase-$operation" $outcome 0 -ResultOnly
    }

    if (-not (Wait-ForegroundSnapshot $Deadline $StopRequest $SnapshotDelay)) { return }
    Write-CaptureObservation $Capture.Path "$phase-after" 'Observed' 0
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
  $file = Write-CaptureObservation $Capture.Path 'symptom-observed' 'Observed' 0 -MarkerUtc $press.ReceivedAt
  Write-Information "症状に気づいた時刻を記録しました。`n$file"
  Send-FocusSafeAcknowledgement
}

function Invoke-FocusSafeRecording($Capture, $Listener, $Deadline, $StopRequest, [switch] $ImeX, [switch] $TipSnapshot) {
  if ($TipSnapshot) {
    Write-Information @"
ロック前と解除後に切り替えを試した結果を記録します。
解除後にキーを押す前の状態も調べるには、-FocusSafe を外して起動してください。

1. 空の入力欄で Mozkey を選び、左 Alt+バッククォートで切り替わるか確認してください。
2. IME を「A」に戻し、Ctrl+Shift+F8 を押してください。
3. 「診断 DLL が応答しました」と出たら、Win+L でロックして解除してください。
4. 同じ入力欄で左 Alt+バッククォートを1回押し、結果に合うキーを押してください。
   Ctrl+Shift+F9   「A」のまま
   Ctrl+Shift+F10  「あ」に切り替わった
5. IME ボタンを左クリック、右クリックの順に1回ずつ試し、Ctrl+Shift+F11 で保存してください。
"@
    $observations = @{
      8 = 'baseline-after', 'Observed', 'ロック前の状態を記録しました。'
      9 = 'unlock-a-stuck', 'SymptomConfirmed', '解除後に A のまま切り替わらない状態を記録しました。'
      10 = 'unlock-a-recovered', 'SymptomNotObserved', '解除後に切り替わる状態を記録しました。'
    }
  } elseif ($ImeX) {
    Write-Information @'
入力欄にカーソルを置いたまま、タスクバーの IME 表示に合わせてキーを押してください。
  「×」が出ている      Ctrl+Shift+F9
  「×」が出ていない    Ctrl+Shift+F8
同じ欄で表示が変わったら、もう一方のキーを押してください。
片方しか記録できなくても、Ctrl+Shift+F11 で保存して終了できます。
'@
    $observations = @{
      8 = 'ime-x-absent', 'Observed', '× が出ていない状態を記録しました。'
      9 = 'ime-x-present', 'Observed', '× が出ている状態を記録しました。'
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
    $file = Write-CaptureObservation $Capture.Path $stepName $outcome 0 -MarkerUtc $press.ReceivedAt -TipSnapshot:$TipSnapshot
    $recorded[$press.Number] = $true
    Write-Information "$message`n$file"
    Send-FocusSafeAcknowledgement
  }
  if ($ImeX) {
    if (-not ($recorded[8] -and $recorded[9])) {
      Write-Warning '「×」の有無を比較するには、同じ入力欄で両方の状態を記録してください。'
    }
  } elseif (-not ($recorded[9] -or $recorded[10])) {
    Write-Warning 'ロック解除後の結果は記録されていません。取れたログは保存先で確認できます。'
  }
}

function Invoke-Recording([int] $Minutes, [switch] $SnapshotsOnly, [switch] $Guided, [switch] $FocusSafe,
    [int] $SnapshotDelay = 5, [switch] $Watch, [switch] $WatchImeX, [switch] $RequireEtw, [switch] $TipSnapshot) {
  if ($TipSnapshot -and -not $FocusSafe -and $SnapshotDelay -eq 0) {
    throw '操作前の待機時間には -DelaySeconds で 1～30 秒を指定してください。'
  }
  Initialize-SnapshotQuery
  $lock = Get-CaptureLock
  if ($null -eq $lock) { throw '別の記録が進行中です。-Action Status で確認し、終了する場合は -Action Stop を実行してください。' }
  $focusSafeListener = $null
  $capture = $null
  try {
    $previous = Get-CurrentCapture
    if ($previous -and -not (Test-Path -LiteralPath (Join-Path $previous.Path 'complete.txt'))) {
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
      Session = "Mozkey472-$id"
      RecordingStartUtc = $startedAt.ToString('o')
      RecordingStartJst = Format-JstTimestamp $startedAt
      ActiveMinutes = if ($Minutes -gt 0) { $Minutes }
      WindowsSessionId = (Get-Process -Id $PID).SessionId
      SnapshotsOnlyRequested = [bool] $SnapshotsOnly
      FocusSafeRequested = $FocusSafe -or $Watch -or $WatchImeX
    }
    if ($TipSnapshot) { $manifest['TipSnapshotRequested'] = $true }
    Write-JsonFile (Join-Path $path 'capture.json') $manifest
    Write-TextFileAtomically $currentFile $name
    $capture = [pscustomobject]@{ Path = $path; Manifest = $manifest }
    Write-Information "保存先 $path"

    if ($SnapshotsOnly) {
      Write-Information '入力先の状態だけを記録します。'
    } else {
      Open-EtwSession $capture -Required:$RequireEtw
    }

    $deadline = if ($Minutes -gt 0) { (Get-ActiveTime) + [uint64] [TimeSpan]::FromMinutes($Minutes).Ticks }
    $request = Join-Path $path 'stop.request'
    if ($Watch) {
      Invoke-SymptomRecording $capture $focusSafeListener $deadline $request
    } elseif ($FocusSafe -or $WatchImeX) {
      Invoke-FocusSafeRecording $capture $focusSafeListener $deadline $request -ImeX:$WatchImeX -TipSnapshot:$TipSnapshot
    } elseif ($TipSnapshot) {
      Invoke-TimedTipRecording $capture $deadline $request $SnapshotDelay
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
  Write-Information "記録を終了しました。保存先 $path"
  Write-Output $path
}

if ($RequireEtw -and ($SnapshotsOnly -or $Action -notin @('Record', 'Watch', 'WatchImeX'))) {
  throw '-RequireEtw は -Action Record、Watch、WatchImeX で使えます。-SnapshotsOnly とは同時に指定できません。'
}
if ($TipSnapshot -and $Action -ne 'Mark' -and ($Action -ne 'Record' -or -not $RequireEtw)) {
  throw '-TipSnapshot は -Action Mark または -Action Record -RequireEtw と一緒に指定してください。'
}
if ($FocusSafe -and $Action -ne 'Record') {
  throw '-FocusSafe は -Action Record と一緒に指定してください。'
}
if ($ObservedAt -and ($FocusSafe -or $Action -in @('Diagnose', 'Watch', 'WatchImeX') -or ($TipSnapshot -and $Action -eq 'Record'))) {
  throw '操作時刻を指定するには、-Action Mark と -ObservedAt を使ってください。'
}
if ($Action -eq 'Diagnose') {
  $selection = Select-DiagnosisAction
  if (-not $selection) { return }
  $Action = $selection
  if ($Action -eq 'Record') {
    if ($SnapshotsOnly) { throw '操作の前後を比べるには、-SnapshotsOnly を外して起動してください。' }
    $RequireEtw = $true
    $TipSnapshot = $true
  } else {
    $SnapshotsOnly = $true
  }
}
[void][IO.Directory]::CreateDirectory($captureRoot)
$timedSnapshotDelay = if ($PSBoundParameters.ContainsKey('DelaySeconds')) { $DelaySeconds } else { 30 }
$watchMinutes = if ($PSBoundParameters.ContainsKey('Minutes')) { $Minutes } else { 0 }
switch ($Action) {
  'Record' {
    Invoke-Recording -Minutes $Minutes -SnapshotsOnly:$SnapshotsOnly -FocusSafe:$FocusSafe -RequireEtw:$RequireEtw `
      -TipSnapshot:$TipSnapshot -SnapshotDelay $timedSnapshotDelay
  }
  { $_ -in @('Watch', 'WatchImeX') } {
    Invoke-Recording -Minutes $watchMinutes -SnapshotsOnly:$SnapshotsOnly -Watch:($Action -eq 'Watch') `
      -WatchImeX:($Action -eq 'WatchImeX') -RequireEtw:$RequireEtw
  }
  'Guided' {
    if ([Console]::IsInputRedirected) { throw 'Guided はキー入力できる PowerShell で実行してください。無人で記録する場合は -Action Record を使ってください。' }
    if ($ObservedAt) { throw '操作時刻を指定するには、-Action Mark と -ObservedAt を使ってください。' }
    Invoke-Recording -Minutes $Minutes -SnapshotsOnly:$SnapshotsOnly -Guided -SnapshotDelay $DelaySeconds
  }
  'Snapshot' {
    Write-CaptureObservation (Initialize-CaptureFolder 'snapshot') $Step $Result $DelaySeconds -Standalone -ObservedAt $ObservedAt
  }
  'Mark' {
    $capture = Get-CurrentCapture
    if (-not $capture -or (Test-Path -LiteralPath (Join-Path $capture.Path 'complete.txt'))) {
      throw '記録は実行されていません。-Action Record で開始するか、-Action Snapshot で状態を保存してください。'
    }
    $markerUtc = [DateTimeOffset]::UtcNow
    if ($TipSnapshot) {
      $etwStart = Join-Path $capture.Path 'etw-start.txt'
      $startLog = if ([IO.File]::Exists($etwStart)) { [IO.File]::ReadAllLines($etwStart) }
      if ('start_status=0' -notin $startLog -or 'mozkey_enable=0' -notin $startLog) {
        throw '内部状態の採取には Mozkey の ETW 記録が必要です。etw-start.txt で start_status=0 と mozkey_enable=0 を確認してください。'
      }
      $stopRequest = Join-Path $capture.Path 'stop.request'
      Initialize-SnapshotQuery
      if (-not (Wait-ForegroundSnapshot $null $stopRequest $DelaySeconds) -or
          [IO.File]::Exists((Join-Path $capture.Path 'complete.txt')) -or
          [IO.File]::Exists((Join-Path $capture.Path 'etw-stop.txt'))) {
        throw '内部状態を採取する前に記録が終了したか、停止が始まりました。'
      }
      $DelaySeconds = 0
    }
    Write-CaptureObservation $capture.Path $Step $Result $DelaySeconds -MarkerUtc $markerUtc -ObservedAt $ObservedAt -TipSnapshot:$TipSnapshot
  }
  'Stop' {
    $lock = Get-CaptureLock
    try {
      $capture = Get-CurrentCapture
      if (-not $capture) { throw '停止する記録がありません。' }
      if (-not (Test-Path -LiteralPath (Join-Path $capture.Path 'complete.txt'))) {
        if ($null -eq $lock) {
          [IO.File]::WriteAllText((Join-Path $capture.Path 'stop.request'), [DateTimeOffset]::UtcNow.ToString('o'), $utf8)
          Write-Information '停止を要求しました。最初の PowerShell に "記録を終了しました" と表示されるまで待ってください。'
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
    if (-not $capture) { Write-Output '記録はまだ始まっていません。'; break }
    if (Test-Path -LiteralPath (Join-Path $capture.Path 'complete.txt')) {
      Write-Information '記録は終了しています。'
    } else {
      Write-Information '記録の終了を確認できません。中断した場合は -Action Stop を実行してください。'
    }
    Write-Output $capture.Path
  }
}
