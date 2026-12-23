#Requires -Version 7.5
param([string] $Binary, [string] $MozkeyRoot)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$collector = Join-Path $PSScriptRoot '../Collect-MozkeyTrace.ps1'
$null = . "$PSScriptRoot/Import-TestScriptFunctions.ps1" $collector
$root = Join-Path ([IO.Path]::GetTempPath()) ("diagnosis analysis " + [guid]::NewGuid())
$utf8 = [Text.UTF8Encoding]::new($false)

function Assert-True($Condition, $Message) {
  if (!$Condition) { throw $Message }
}

# Exercise the real ZIP writer, including target filtering and TIP reply matching.
function New-Example([int] $Recovery = 0, [switch] $Loss, [switch] $Mismatch, [switch] $Retry,
    [switch] $NoTip, [string] $Layout = 'US', [switch] $BrokenPair, [switch] $FailedBaseline,
    [switch] $NoRecoveryEvent, [switch] $LeftClick, [switch] $EarlyRecovery) {
  $path = Join-Path $root ([guid]::NewGuid())
  $diagnosis = @{
    Keyboard = 'External'; Layout = $Layout; Target = 'External'; Encrypt = $false
    TraceComplete = !$Loss; Trials = @()
  }
  $trace = @('utc,pid,tid,source,event_id,event,details,jst')
  foreach ($id in 1,2) {
    $locked = $id -eq 2
    $prefix = "2026-01-01T00:00:0$id"
    $answer = if ($locked -and !$Recovery) { 'A' } else { 'Hiragana' }
    if ($FailedBaseline -and !$locked) { $answer = 'A' }
    if ($LeftClick) { $answer = if ($answer -eq 'A') { 'NoChange' } else { 'Switched' } }
    $diagnosis.Trials += @{
      Id = $id; PairId = if ($locked -and $BrokenPair) { 2 } else { 1 }
      Operation = if ($LeftClick) { 'ClickLeft' } else { 'Toggle' }
      Method = if (!$LeftClick) { $Layout }
      Locked = $locked
      Answer = $answer; ProcessId = 1; ThreadId = 2; Status = 'Recorded'
      StartUtc = "$prefix.100Z"; EndUtc = "$prefix.900Z"
    }
    $dir = [IO.Directory]::CreateDirectory((Join-Path $path "trial-$id"))
    $reply = if ($NoTip) { 'TaskWindowUnavailable' } else { 'Acknowledged' }
    $rows = @(
      'utc,pid,tid,source,event,details'
      "$prefix.000Z,1,2,win32,baseline,stable=True focus=True"
      if ($locked) {
        "$prefix.010Z,,,win32,session.lock,"
        "$prefix.020Z,,,win32,session.unlock,"
        if ($Retry) { "$prefix.030Z,1,2,win32,target.retry,reason=FocusMissing" }
      }
      "$prefix.100Z,1,2,win32,before,stable=True focus=True"
      "$prefix.200Z,1,2,win32,tip.reply,$reply"
      "$prefix.300Z,1,2,win32,toggle.down,device=PRIVATE_CANARY"
      "$prefix.400Z,1,2,win32,toggle.up,"
      "$prefix.700Z,1,2,win32,after,stable=True focus=True"
      "$prefix.800Z,1,2,win32,tip.reply,$reply"
    )
    [IO.File]::WriteAllLines((Join-Path $dir.FullName 'win32.csv'), $rows)
    if ($NoTip) { continue }
    $managed = [int](!$locked)
    $after = [int](!$locked -or $Recovery)
    $build = if ($Mismatch -and $locked) { 1 - $Recovery } else { $Recovery }
    $trace += @(
      "$prefix.110Z,1,2,mozkey,1,tip.diagnostic.build,version=10400 recovery=$Recovery,"
      "$prefix.120Z,1,2,mozkey,1,tip.focus.snapshot,hr=0 document=1 top_hr=0 context=1 managed=$managed,"
      if ($LeftClick) {
        "$prefix.305Z,1,2,mozkey,1,tip.button.left,full_context_menu_enabled=0,"
        "$prefix.310Z,1,2,mozkey,1,tip.mode.context,hr=0 context=1 managed=$managed,"
      } else { "$prefix.310Z,1,2,mozkey,1,tip.keyboard.down,key=25 context=1 managed=$managed open=0," }
      if ($locked -and $Recovery -and !$NoRecoveryEvent) {
        $at = if ($EarlyRecovery) { '250' } else { '315' }
        "$prefix.${at}Z,1,2,mozkey,1,tip.context.recovery,document=1 managed=1,"
      }
      if (!$LeftClick) { "$prefix.320Z,1,2,mozkey,1,tip.keyboard.down_result,hr=0 eaten=$after open=$after," }
      "$prefix.710Z,1,2,mozkey,1,tip.diagnostic.build,version=10400 recovery=$build,"
      "$prefix.720Z,1,2,mozkey,1,tip.focus.snapshot,hr=0 document=1 top_hr=0 context=1 managed=$after,"
    )
  }
  [IO.File]::WriteAllLines((Join-Path $path 'events.csv'), $trace)
  return (Save-ImmediateDiagnosis $path $diagnosis).Path
}

try {
  $stock = New-Example
  $raw = & $collector -AnalyzeZip $stock
  $result = $raw | ConvertFrom-Json
  $locked = $result.trials[1]
  Assert-True ($result.trials[0].before -eq 1 -and $locked.before -eq 0 -and $locked.after -eq 0 -and
    $locked.recovery -eq 0 -and $locked.answer -ceq 'A') 'Lost the before/after context or operator answer.'
  Assert-True (($locked.evidence.stage -join ',') -ceq 'RawDown,UnmanagedKey,NotConsumed,RawUp' -and
    $locked.evidence[1].row -eq 10) 'Did not identify the actual callback and result in timeline.csv.'
  Assert-True ($raw -notmatch 'PRIVATE_CANARY|2026-01-01|key=25') 'Returned unfiltered log data.'
  $fixed = New-Example -Recovery 1
  $recovered = (& $collector -AnalyzeZip $fixed | ConvertFrom-Json).trials[1]
  Assert-True ($recovered.after -eq 1 -and $recovered.evidence.stage -contains 'Recovered') 'Lost the recovery event.'
  foreach ($example in (New-Example -Loss),(New-Example -Mismatch),(New-Example -NoTip)) {
    $unknown = (& $collector -AnalyzeZip $example | ConvertFrom-Json).trials[1]
    Assert-True ($null -eq $unknown.recovery -and $unknown.quality -ne 'Paired') 'Inferred a valid build from missing or contradictory evidence.'
  }
  $retry = (& $collector -AnalyzeZip (New-Example -Retry) | ConvertFrom-Json).trials[1]
  Assert-True $retry.manualReturn 'Confused manual return with automatic recovery.'
  # A click being scheduled is not evidence that the server accepted it.
  foreach ($case in @(
    @('tip.mode.context','hr=-1 context=0 managed=0','ContextQueryFailed'),
    @('tip.mode.context','hr=0 context=0 managed=0','ContextUnconfirmed'),
    @('tip.mode.context','hr=0 context=1 managed=0','UnmanagedMode'),
    @('tip.keyboard.test_down_result','key=25 hr=-1 eaten=0 open=0','TestKeyError'),
    @('tip.keyboard.observation','tested=0 down=0 preserved=0 toggle=0','NoCallbackObserved'),
    @('tip.keyboard.observation','tested=1 down=0 preserved=0 toggle=0','OtherCallback'),
    @('tip.mode.edit_result','hr=-2147467259','EditFailed'),
    @('tip.mode.server_command','sent=0','SendFailed'),
    @('tip.mode.edit_request','hr=0 session_hr=-1 open=1','EditRequestFailed'),
    @('tip.context.recovery','document=0 managed=0','DocumentUnconfirmed'),
    @('tip.keyboard.test_down','key=25 context=1 managed=0 open=0','UnmanagedTest'),
    @('tip.keyboard.preserved','context=1 managed=0 mapped_key=25','UnmanagedPreserved'),
    @('tip.mode.open_change','scheduled=1 open=0','Closed')
  )) {
    $stage = Get-DiagnosticStage @{ source = 'mozkey'; event = $case[0]; details = $case[1] }
    Assert-True ($stage -ceq $case[2]) "Incorrect evidence for $($case[0])."
  }
  # #545 affects key dispatch and switching via the IME button. Do not infer
  # recovery from the user's answer unless the actual path was observed.
  foreach ($click in $false,$true) {
    $original = New-Example -LeftClick:$click
    $patched = New-Example -LeftClick:$click -Recovery 1
    $comparison = & $collector -AnalyzeZip $original -RecoveryZip $patched | ConvertFrom-Json
    Assert-True ($comparison.comparisons.Count -eq 1 -and $comparison.comparisons[0].outcome -ceq 'RecoveryObserved') 'Missed an observed recovery.'
  }
  foreach ($invalid in $stock,(New-Example -Recovery 1 -Retry),(New-Example -Recovery 1 -Mismatch),
      (New-Example -Recovery 1 -Loss),(New-Example -Recovery 1 -Layout JIS),(New-Example -Recovery 1 -BrokenPair),
      (New-Example -Recovery 1 -FailedBaseline),(New-Example -Recovery 1 -NoTip)) {
    $comparison = & $collector -AnalyzeZip $stock -RecoveryZip $invalid | ConvertFrom-Json
    Assert-True ($comparison.comparisons[0].outcome -ceq 'Inconclusive') 'Unmatched conditions were compared.'
  }
  $unverified = & $collector -AnalyzeZip $stock -RecoveryZip (New-Example -Recovery 1 -NoRecoveryEvent) | ConvertFrom-Json
  Assert-True ($unverified.comparisons[0].outcome -ceq 'AnswerChanged') 'Claimed recovery from an improved answer alone.'
  $early = & $collector -AnalyzeZip $stock -RecoveryZip (New-Example -Recovery 1 -EarlyRecovery) | ConvertFrom-Json
  Assert-True ($early.comparisons[0].outcome -ceq 'AnswerChanged') 'Borrowed a recovery event preceding the callback.'
  $same = & $collector -AnalyzeZip $stock -RecoveryZip (New-Example -Recovery 0) | ConvertFrom-Json
  Assert-True ($same.comparisons[0].outcome -ceq 'Inconclusive') 'Compared two stock builds.'
  if ($Binary) {
    $contrast = & $Binary -AnalyzeZip $stock -RecoveryZip $fixed
    Assert-True (!$LASTEXITCODE -and ($contrast | ConvertFrom-Json).comparisons[0].outcome -ceq 'RecoveryObserved') 'Lost the bundled comparison.'
    $output = & $Binary -AnalyzeZip $stock
    Assert-True (!$LASTEXITCODE -and ($output | ConvertFrom-Json).trials[1].before -eq 0) 'The bundled command lost the analysis.'
  }
  if ($MozkeyRoot) {
    $prepare = Join-Path $PSScriptRoot '../New-AnalysisWorkspace.ps1'
    $case = & $prepare -MozkeyRoot $MozkeyRoot -AnalyzeZip $stock -RecoveryZip $fixed
    try {
      $files = @(Get-ChildItem -LiteralPath $case -File -Recurse -Force)
      $unexpected = @($files | Where-Object Extension -notin '.cc','.h','.json','.md')
      Assert-True ($files.Count -eq 14 -and !$unexpected.Count) 'Unexpected workspace contents.'
      $summary = Get-Content -LiteralPath "$case/analysis.json" -Raw
      Assert-True ($summary -notmatch 'PRIVATE_CANARY|2026-01-01' -and
        ($summary | ConvertFrom-Json).comparisons[0].outcome -eq 'RecoveryObserved') 'Unexpected summary.'
      $source = 'src/win32/tip/tip_keyevent_handler.cc'
      $baseCode = Get-Content -LiteralPath "$case/stock/$source" -Raw
      $patchedCode = Get-Content -LiteralPath "$case/patched/$source" -Raw
      Assert-True ($baseCode -notmatch 'GetOrCreatePrivateContext' -and $patchedCode -match 'GetOrCreatePrivateContext') 'Missing control or intervention.'
      Assert-True ((Get-Content -LiteralPath "$case/INSTRUCTIONS.md" -Raw) -match '1e1e7e4d25a30110789b045b2261482610417873') 'Lost pinned source identity.'
    } finally {
      if ($case) { Remove-Item -LiteralPath $case -Recurse -Force }
    }
  }
  $zip = [IO.Compression.ZipFile]::Open($stock, 'Update')
  try { $null = $zip.CreateEntry('trial-2/timeline.csv') } finally { $zip.Dispose() }
  $rejected = $false
  try { & $collector -AnalyzeZip $stock } catch { $rejected = $true }
  Assert-True $rejected 'Accepted duplicate evidence.'
  Write-Host 'PASS offline diagnosis analysis'
} finally {
  if ([IO.Directory]::Exists($root)) { Remove-Item -LiteralPath $root -Recurse -Force }
}
