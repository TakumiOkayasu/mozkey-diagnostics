#Requires -Version 7.0

[CmdletBinding()]
param(
  [string] $TipDll,
  [switch] $ExpectFixed
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$InformationPreference = 'Continue'

function Get-EmulationCase([switch] $ExpectFixed) {
  'focused-key'
  'focused-left'
  if ($ExpectFixed) {
    'restored-key'
    'restored-left'
    'restored-right'
  } else {
    'restored-combined'
  }
}

function Read-ProbeResult($Lines, $Operation) {
  $keys = @('ForegroundUnchanged', 'ThreadFocusUnchanged')
  if ($Operation -in @('right', 'combined')) {
    $keys += 'TooltipPresent', 'MenuApiReached', 'MenuOwnerExpected', 'MenuItems'
    if ($Operation -eq 'combined') { $keys += 'KeyOpened', 'LeftOpened' }
  } else {
    $keys += 'ImeOpened'
  }

  $measurements = @{}
  foreach ($key in $keys) {
    $pattern = if ($key -eq 'MenuItems') { '^MenuItems=\d{1,9}$' } else { "^$key=[01]$" }
    $matchingLines = @(@($Lines) -match $pattern)
    if ($matchingLines.Count -ne 1) { return }
    $measurements[$key] = [int] $matchingLines[0].Split('=')[1]
  }
  if ($measurements.ForegroundUnchanged -eq 1 -and $measurements.ThreadFocusUnchanged -eq 1) {
    return $measurements
  }
}

function Get-EmulationOutcome($Measurements, [switch] $ExpectFixed) {
  foreach ($caseName in (Get-EmulationCase -ExpectFixed:$ExpectFixed)) {
    if (-not $Measurements.ContainsKey($caseName)) { return 'Incomplete' }
  }
  if ($Measurements['focused-key'].ImeOpened -ne 1 -or $Measurements['focused-left'].ImeOpened -ne 1) {
    return 'BaselineFailed'
  }
  if ($ExpectFixed) {
    $switchingMatched = $Measurements['restored-key'].ImeOpened -eq 1 -and $Measurements['restored-left'].ImeOpened -eq 1
    $menu = $Measurements['restored-right']
  } else {
    $menu = $Measurements['restored-combined']
    $switchingMatched = $menu.KeyOpened -eq 0 -and $menu.LeftOpened -eq 0
  }
  if ($switchingMatched -and $menu.TooltipPresent -eq 1 -and $menu.MenuApiReached -eq 1 -and
      $menu.MenuOwnerExpected -eq 1 -and $menu.MenuItems -gt 0) { return 'Matched' }
  return 'Different'
}

function Write-EmulationNotice($Message) {
  Write-Information $Message
  Add-Content -LiteralPath $summaryPath -Value $Message -Encoding UTF8
}

function Show-SwitchResult($Label, $Opened) {
  $result = if ($Opened) { '日本語入力に切り替わった' } else { '日本語入力に切り替わらなかった' }
  Write-EmulationNotice "${Label}で$result。"
}

function Show-ProbeResult($Operation, $Measurements) {
  switch ($Operation) {
    'key' { Show-SwitchResult 'Alt＋バッククォート' $Measurements.ImeOpened }
    'left' { Show-SwitchResult 'IME ボタンの左クリック' $Measurements.ImeOpened }
    'combined' {
      Show-SwitchResult 'Alt＋バッククォート' $Measurements.KeyOpened
      if ($Measurements.KeyOpened) {
        $leftResult = if ($Measurements.LeftOpened) { 'オンのままだった' } else { 'オフになった' }
        Write-EmulationNotice "左クリック後、IME は$leftResult。"
      } else {
        Show-SwitchResult 'IME ボタンの左クリック' $Measurements.LeftOpened
      }
    }
  }
  if ($Operation -in @('right', 'combined')) {
    $tooltip = if ($Measurements.TooltipPresent) { '取得できた' } else { '取得できなかった' }
    Write-EmulationNotice "ツールチップ文言を$tooltip。"
    if ($Measurements.MenuApiReached) {
      Write-EmulationNotice "右クリック処理が TrackPopupMenu に到達した（$($Measurements.MenuItems) 項目）。"
    } else {
      Write-EmulationNotice '右クリック処理が TrackPopupMenu に到達しなかった。'
    }
  }
}

function Invoke-EmulationCase($CaseName) {
  $focus, $operation = $CaseName.Split('-')
  $focusLabel = if ($focus -eq 'focused') { '最初から入力先にフォーカスがある状態' } else { 'フォーカスを元の入力先に戻した状態' }
  $operationLabel = switch ($operation) {
    'key' { 'Alt＋バッククォート' }
    'left' { 'IME ボタンの左クリック' }
    'right' { 'ツールチップの文言取得と右クリック処理' }
    'combined' { '入力切り替え、ツールチップの文言取得、右クリック処理' }
  }
  Write-EmulationNotice "${operationLabel}を試します（${focusLabel}）。"
  $stdout = Join-Path $logDir "$CaseName.stdout.txt"
  $stderr = Join-Path $logDir "$CaseName.stderr.txt"
  $arguments = '{0} {1} "{2}" "{3}"' -f $focus, $operation, $manifestPath, $privateTip
  $startInfo = [Diagnostics.ProcessStartInfo]::new($probe, $arguments)
  $startInfo.UseShellExecute = $false
  $startInfo.CreateNoWindow = $true
  $startInfo.RedirectStandardOutput = $true
  $startInfo.RedirectStandardError = $true
  $startInfo.StandardOutputEncoding = [Text.Encoding]::UTF8
  $startInfo.StandardErrorEncoding = [Text.Encoding]::UTF8
  $process = [Diagnostics.Process]::Start($startInfo)
  try {
    $output = $process.StandardOutput.ReadToEndAsync()
    $errors = $process.StandardError.ReadToEndAsync()
    $timedOut = -not $process.WaitForExit(30000)
    if ($timedOut -and -not $process.HasExited) { $process.Kill() }
    if (-not [Threading.Tasks.Task]::WaitAll([Threading.Tasks.Task[]] @($output, $errors), 5000)) {
      Write-EmulationNotice '隔離プロセスの出力を読み取れませんでした。'
      return
    }
    [IO.File]::WriteAllText($stdout, $output.Result)
    [IO.File]::WriteAllText($stderr, $errors.Result)
    if ($timedOut) {
      Write-EmulationNotice "隔離プロセスが30秒以内に終了しませんでした。$CaseName.stderr.txt を確認してください。"
      return
    }
    if ($process.ExitCode -ne 0) {
      Write-EmulationNotice "隔離プロセスの準備または測定に失敗しました（終了コード $($process.ExitCode)）。$CaseName.stderr.txt を確認してください。"
      return
    }
    $measurements = Read-ProbeResult ($output.Result -split '\r?\n') $operation
    if ($null -eq $measurements) {
      Write-EmulationNotice "結果の読み取りに失敗したか、実行中にフォーカスが変わりました。$CaseName.stdout.txt を確認し、テスト中は操作せずにもう一度実行してください。"
      return
    }
    Show-ProbeResult $operation $measurements
    return $measurements
  } finally {
    try {
      if (-not $process.HasExited) {
        $process.Kill()
        [void] $process.WaitForExit(5000)
      }
    } finally {
      $process.Dispose()
    }
  }
}

$summaryPath = $null
$privateTip = $null
$manifestPath = $null
try {
  $stamp = [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss')
  $id = [Guid]::NewGuid().ToString('N').Substring(0, 8)
  $logDir = Join-Path $PSScriptRoot "captures\emulation-$stamp-$id"
  [void] [IO.Directory]::CreateDirectory($logDir)
  $summaryPath = Join-Path $logDir 'summary.txt'
  Write-EmulationNotice "保存先 $logDir"
  Write-EmulationNotice '隔離プロセスで TSF のフォーカス復帰を試します。テスト中はキーボードやマウスの操作を控えてください。'
  Write-EmulationNotice 'ツールチップとメニューの表示は、実際にロックを解除してから確認してください。'
  if (-not [Environment]::Is64BitProcess) { throw '64 ビット版の PowerShell 7 以降で実行してください。' }

  if (-not $TipDll) { $TipDll = Join-Path $PSScriptRoot 'diagnostic-tip\mozc_tip64.dll' }
  $probe = Join-Path $PSScriptRoot 'Mozkey472Emulation.exe'
  if (-not (Test-Path -LiteralPath $probe -PathType Leaf)) { throw "$probe が見つかりません。配布ファイルを確認してください。" }
  & (Join-Path $PSScriptRoot 'Build-NativeHelpers.ps1') -VerifyOnly -Name Mozkey472Emulation
  if (-not (Test-Path -LiteralPath $TipDll -PathType Leaf)) { throw "DLL が見つかりません。$TipDll を確認してください。" }
  $sourceTip = (Resolve-Path -LiteralPath $TipDll).ProviderPath
  Write-EmulationNotice "検証する DLL $sourceTip"

  $privateTip = Join-Path $logDir 'mozc_tip64.dll'
  $manifestPath = Join-Path $logDir 'test.manifest'
  Copy-Item -LiteralPath $sourceTip -Destination $privateTip
  @'
<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <assemblyIdentity type="win32" name="Mozkey472.PrivateProbe" version="1.0.0.0" processorArchitecture="amd64"/>
  <file name="mozc_tip64.dll">
    <comClass clsid="{10A67BC8-22FA-4A59-90DC-2546652C56BF}" threadingModel="Apartment"/>
  </file>
</assembly>
'@ | Set-Content -LiteralPath $manifestPath -Encoding ASCII

  $measurements = @{}
  foreach ($caseName in (Get-EmulationCase -ExpectFixed:$ExpectFixed)) {
    $measurement = Invoke-EmulationCase $caseName
    if ($null -eq $measurement) { break }
    $measurements[$caseName] = $measurement
  }
  $outcome = Get-EmulationOutcome $measurements -ExpectFixed:$ExpectFixed
  $exitCode = switch ($outcome) {
    'Matched' {
      Write-EmulationNotice '結論　想定した隔離動作を確認しました。'
      0
    }
    'Different' {
      Write-EmulationNotice '結論　測定結果が想定した隔離動作と異なりました。'
      1
    }
    default {
      if ($outcome -eq 'BaselineFailed') {
        Write-EmulationNotice '最初から入力先にフォーカスがある状態で日本語入力に切り替わらず、復帰後の結果と比較できません。'
      }
      Write-EmulationNotice '結論　判定に必要な隔離ログを取得できませんでした。保存先のログを確認してください。'
      2
    }
  }
} catch {
  $message = "隔離テストを完了できませんでした。`n$($_.Exception.Message)"
  if ($summaryPath -and (Test-Path -LiteralPath $summaryPath -PathType Leaf)) {
    Write-EmulationNotice $message
    Write-EmulationNotice '結論　判定に必要な隔離ログを取得できませんでした。'
  } else {
    Write-Warning $message
  }
  $exitCode = 2
} finally {
  foreach ($temporaryFile in @($privateTip, $manifestPath)) {
    if ($temporaryFile) { Remove-Item -LiteralPath $temporaryFile -Force -ErrorAction SilentlyContinue }
  }
}
exit $exitCode
