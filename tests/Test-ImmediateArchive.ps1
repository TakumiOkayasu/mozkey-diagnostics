#Requires -Version 7.5
param([string] $Binary)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$null = . "$PSScriptRoot/Import-TestScriptFunctions.ps1" "$PSScriptRoot/../Collect-MozkeyTrace.ps1"
$utf8 = [Text.UTF8Encoding]::new($false)
$root = Join-Path ([IO.Path]::GetTempPath()) ('mozkey-immediate-' + [guid]::NewGuid().ToString('N'))

function Assert-True($Condition, $Message) {
  if (!$Condition) { throw $Message }
}

function Add-TrialSamples($Path, $Id, $Start, $End) {
  $trial = Join-Path $Path "trial-$Id"
  [void][IO.Directory]::CreateDirectory($trial)
  [IO.File]::WriteAllLines((Join-Path $trial 'win32.csv'), @(
    'utc,pid,tid,source,event,details'
    "$Start,1,2,win32,baseline,stable=True focus=True"
    "$Start,1,2,win32,before,stable=True focus=True"
    "$End,1,2,win32,after,stable=True focus=True"
  ))
  return $trial
}

function Read-Entry($Zip, $Name) {
  $reader = [IO.StreamReader]::new($Zip.GetEntry($Name).Open())
  try { return $reader.ReadToEnd() } finally { $reader.Dispose() }
}

$diagnosis = @{
  Keyboard = 'Internal'; Layout = 'Unknown'; Target = 'External'; Encrypt = $false; TraceComplete = $true
  InputText = 'PRIVATE_INPUT_CANARY'
  Trials = @(
    @{ Id = 1; PairId = 1; Operation = 'Toggle'; Locked = $false; Status = 'Recorded'; Answer = 'A'; Method = 'JIS'
       ProcessId = 1; ThreadId = 2; StartUtc = '2026-01-01T00:00:00.000Z'; EndUtc = '2026-01-01T00:00:01.000Z' }
    @{ Id = 2; PairId = 1; Operation = 'Toggle'; Locked = $true; Status = 'Recorded'; Answer = 'Unknown'; Method = 'JIS'
       ProcessId = 1; ThreadId = 2; StartUtc = '2026-01-01T00:00:01.000Z'; EndUtc = '2026-01-01T00:00:02.000Z' }
    @{ Id = 3; Operation = 'Hover'; Locked = $false; Status = 'NotAttempted'; Answer = 'NotAttempted' }
    @{ Id = 4; Operation = 'Hover'; Locked = $true; Status = 'Unavailable'; MissingReason = 'FocusWindowChanged' }
  )
}

try {
  $first = Add-TrialSamples $root 1 '2026-01-01T00:00:00.000Z' '2026-01-01T00:00:01.000Z'
  $second = Add-TrialSamples $root 2 '2026-01-01T00:00:01.000Z' '2026-01-01T00:00:02.000Z'
  $null = Add-TrialSamples $root 4 '2026-01-01T00:00:00.000Z' '2026-01-01T00:00:01.000Z'
  [IO.File]::WriteAllLines((Join-Path $first 'win32.csv'), @(
    'utc,pid,tid,source,event,details'
    '2026-01-01T00:00:00.0000000Z,1,2,win32,baseline,stable=True focus=True'
    '2026-01-01T00:00:00.1000000Z,1,2,win32,before,stable=True focus=True'
    '2026-01-01T00:00:00.1000000Z,1,2,win32,tip.reply,Acknowledged'
    '2026-01-01T00:00:00.8000000Z,1,2,win32,after,stable=True focus=True'
    '2026-01-01T00:00:00.8000000Z,1,2,win32,tip.reply,Acknowledged'
  ))
  [IO.File]::AppendAllText((Join-Path $second 'win32.csv'), '2026-01-01T00:00:02.000Z,1,2,win32,tip.reply,Acknowledged')
  $trace = Join-Path $root 'events.csv'
  [IO.File]::WriteAllLines($trace, @(
    'utc,pid,tid,source,event_id,event,details,jst'
    '2026-01-01T00:00:00.100Z,1,2,mozkey,2,tip.focus.snapshot,hr=0 document=1 top_hr=0 context=1 managed=0,2026-01-01T09:00:00.100+09:00'
    '2026-01-01T00:00:00.500Z,1,2,mozkey,1,first,,2026-01-01T09:00:00.500+09:00'
    '2026-01-01T00:00:00.501Z,1,3,mozkey,1,foreign-thread,,2026-01-01T09:00:00.501+09:00'
    '2026-01-01T00:00:00.502Z,3,2,mozkey,1,foreign-process,,2026-01-01T09:00:00.502+09:00'
    '2026-01-01T00:00:00.800Z,1,2,mozkey,2,tip.focus.snapshot,hr=0 document=1 top_hr=0 context=1 managed=1,2026-01-01T09:00:00.800+09:00'
    '2026-01-01T00:00:01.000Z,1,2,windows-tsf-msctf,1,second,,2026-01-01T09:00:01.000+09:00'
  ))
  $rawFiles = @((Join-Path $root 'events.etl'), (Join-Path $root 'capture.json'), (Join-Path $first 'notes.txt'))
  foreach ($file in $rawFiles) { [IO.File]::WriteAllText($file, 'PRIVATE_INPUT_CANARY') }

  $result = Save-ImmediateDiagnosis $root $diagnosis
  $destination = Join-Path $root 'diagnostics.zip'
  Assert-True ($result.Path -ceq $destination) 'Did not return the published archive.'
  $zip = [IO.Compression.ZipFile]::OpenRead($destination)
  try {
    $names = ($zip.Entries.FullName | Sort-Object) -join ','
    $allowed = 'capture.json','trial-1/events.csv','trial-1/timeline.csv','trial-1/win32.csv',
      'trial-2/events.csv','trial-2/timeline.csv','trial-2/win32.csv','trial-4/timeline.csv','trial-4/win32.csv'
    Assert-True ($names -ceq ($allowed -join ',')) 'Archive contains an unexpected entry.'
    $one = Read-Entry $zip 'trial-1/events.csv'
    $two = Read-Entry $zip 'trial-2/events.csv'
    Assert-True ($one -match ',first,' -and $one -notmatch 'second|foreign-') 'Leaked events outside the first trial.'
    Assert-True ($two -match ',second,' -and $two -notmatch 'first|foreign-') 'Leaked events outside the second trial.'
    $report = Read-Entry $zip 'capture.json' | ConvertFrom-Json -AsHashtable
    Assert-True ($report.trials[0].answer -ceq 'A' -and $report.trials[1].answer -ceq 'Unknown' -and $report.trials[2].status -ceq 'NotAttempted') 'Conflated answers, observations, or skipped trials.'
    Assert-True ($report.trials[0].pairId -eq 1 -and $report.trials[1].pairId -eq 1 -and $null -eq $report.trials[2].pairId) 'Lost baseline and unlock pairing.'
    Assert-True ($report.trials[0].events.mozkey -eq 3 -and $report.trials[0].events.windowsTsf -eq 0 -and
      $report.trials[1].events.windowsTsf -eq 1 -and $null -eq $report.trials[2].events) 'Incorrect or misleading provider counts.'
    Assert-True ($report.trials[0].tip -ceq 'Paired' -and $report.trials[1].tip -ceq 'Unmatched') 'Missed same-instant TIP replies with different timestamp precision or borrowed replies from another trial.'
    Assert-True ($report.trials[3].missingReason -ceq 'FocusWindowChanged' -and $report.trials[3].eventsUnavailableReason -ceq 'TargetUnconfirmed' -and
      (Read-Entry $zip 'trial-4/win32.csv') -notmatch ',1,2,') 'Attributed evidence to an unconfirmed target.'
    foreach ($entry in $zip.Entries) {
      Assert-True ((Read-Entry $zip $entry.FullName) -notmatch 'PRIVATE_INPUT_CANARY') 'Included private data in the archive.'
    }
  } finally { $zip.Dispose() }
  Assert-True (($result | ConvertTo-Json -Depth 10) -notmatch 'PRIVATE_INPUT_CANARY') 'Included private data in the returned result.'

  # The same thread also produced events while locked and during manual recovery.
  # Only automatic focus recovery between unlock and the retry prompt belongs in the ZIP.
  $resume = Join-Path $root 'resume'
  $trial = Add-TrialSamples $resume 2 '2026-01-01T00:00:00.000Z' '2026-01-01T00:00:02.000Z'
  [IO.File]::WriteAllLines((Join-Path $trial 'win32.csv'), @(
    'utc,pid,tid,source,event,details'
    '2026-01-01T00:00:00.000Z,1,2,win32,baseline,stable=True focus=True'
    '2026-01-01T00:00:00.100Z,,,win32,session.lock,'
    '2026-01-01T00:00:00.400Z,,,win32,session.unlock,'
    '2026-01-01T00:00:00.800Z,1,2,win32,target.retry,reason=FocusMissing'
    '2026-01-01T00:00:01.000Z,1,2,win32,before,stable=True focus=True'
    '2026-01-01T00:00:02.000Z,1,2,win32,after,stable=True focus=True'
  ))
  [IO.File]::WriteAllLines((Join-Path $resume 'events.csv'), @(
    'utc,pid,tid,source,event_id,event,details,jst'
    '2026-01-01T00:00:00.399Z,1,2,mozkey,2,tip.focus.document,document=1,'
    '2026-01-01T00:00:00.400Z,1,2,mozkey,2,tip.focus.thread_return,hr=0 document=1,'
    '2026-01-01T00:00:00.500Z,1,3,mozkey,2,tip.focus.document,document=1,'
    '2026-01-01T00:00:00.600Z,1,2,mozkey,2,tip.keyboard.down,key=25,'
    '2026-01-01T00:00:00.601Z,1,2,mozkey,2,tip.focus.document,document=1 key=25,'
    '2026-01-01T00:00:00.650Z,1,2,mozkey,2,tip.context.registered,source=1 edit=1 layout=1,'
    '2026-01-01T00:00:00.799Z,1,2,windows-tsf-msctf,52,thread_focus.gain.start,,'
    '2026-01-01T00:00:00.800Z,1,2,mozkey,2,tip.focus.document,document=1,'
    '2026-01-01T00:00:01.000Z,1,2,mozkey,2,tip.keyboard.down,key=192,'
  ))
  $single = $diagnosis.Clone()
  $single.Trials = @($diagnosis.Trials[1])
  $archive = Save-ImmediateDiagnosis $resume $single
  $zip = [IO.Compression.ZipFile]::OpenRead($archive.Path)
  try {
    $events = (Read-Entry $zip 'trial-2/events.csv') | ConvertFrom-Csv
    Assert-True (($events.event -join ',') -ceq 'tip.focus.thread_return,tip.context.registered,thread_focus.gain.start,tip.keyboard.down' -and
      $events[-1].details -ceq 'key=192') 'Missing unlock context or expanded the privacy boundary.'
    $timeline = (Read-Entry $zip 'trial-2/timeline.csv') | ConvertFrom-Csv
    Assert-True (($timeline.event -join ',') -match 'session.unlock,tip.focus.thread_return,tip.context.registered,thread_focus.gain.start,target.retry') 'Lost focus recovery ordering.'
  } finally { $zip.Dispose() }

  $samplePath = Join-Path $trial 'win32.csv'
  $rows = @(Import-Csv -LiteralPath $samplePath | Where-Object event -ne 'target.retry')
  $rows[3].utc = '2026-01-01T00:00:07.000Z'
  $rows | Export-Csv -LiteralPath $samplePath
  $window = Get-ResumeWindow $samplePath ([DateTimeOffset]$rows[3].utc)
  Assert-True ($window.End -eq $window.Unlock.AddSeconds(5)) 'Extended automatic recovery beyond five seconds.'
  $rows[2].event = 'unavailable'
  $rows | Export-Csv -LiteralPath $samplePath
  Assert-True ($null -eq (Get-ResumeWindow $samplePath ([DateTimeOffset]$rows[3].utc))) 'Accepted recovery without an unlock.'

  $original = (Get-FileHash -LiteralPath $destination).Hash
  $failure = try { Save-ImmediateDiagnosis $root $diagnosis } catch { $_ }
  Assert-True ($failure -is [Management.Automation.ErrorRecord] -and (Get-FileHash -LiteralPath $destination).Hash -eq $original) 'Replaced a completed archive.'

  [IO.File]::Delete($destination)
  $diagnosis.Encrypt = $true
  $prompts = [Collections.Generic.List[string]]::new()
  $cancelPassword = { $prompts.Add('cancel'); $null }.GetNewClosure()
  $failure = try { Save-ImmediateDiagnosis $root $diagnosis -ReadPassword $cancelPassword } catch { $_ }
  Assert-True ($failure -is [Management.Automation.ErrorRecord] -and ![IO.File]::Exists($destination)) 'Published unencrypted data after encryption cancelled.'
  Assert-True ($prompts.Count -eq 1) 'Did not handle cancellation from the password dialog.'
  Assert-True ([IO.File]::Exists($trace) -and [IO.File]::Exists((Join-Path $first 'win32.csv'))) 'Lost the stopped capture after cancellation.'

  $withoutTrace = Join-Path $root 'unavailable'
  $null = Add-TrialSamples $withoutTrace 1 '2026-01-01T00:00:00.000Z' '2026-01-01T00:00:01.000Z'
  $diagnosis.Encrypt = $false
  $diagnosis.TraceComplete = $false
  $diagnosis.Trials = @($diagnosis.Trials[0])
  $failure = & {
    function Write-CaptureZip($Files, $Temporary) {
      [IO.File]::WriteAllText($Temporary, 'incomplete')
      throw 'Disk full'
    }
    try { Save-ImmediateDiagnosis $withoutTrace $diagnosis } catch { $_ }
  }
  Assert-True ($failure.Exception.Message -ceq 'Disk full' -and
    (@(Get-ChildItem -LiteralPath $withoutTrace -Force).Name -join ',') -ceq 'trial-1') 'Published or kept temporary archive data after disk failure.'
  $retry = Save-ImmediateDiagnosis $withoutTrace $diagnosis
  Assert-True ($null -eq $retry.Report.trials[0].events -and !$retry.Report.traceComplete -and
    $retry.Report.trials[0].eventsUnavailableReason -ceq 'TraceUnavailable') 'Reported unavailable ETW as decoded zero or complete.'

  if ($Binary) {
    $package = & $Binary --package | ConvertFrom-Json
    $diagnosis.Encrypt = $true
    $password = [guid]::NewGuid().ToString('N')
    $encrypted = Save-ImmediateDiagnosis $root $diagnosis -ReadPassword ({ $password }.GetNewClosure())
    $zip = [ICSharpCode.SharpZipLib.Zip.ZipFile]::new($encrypted.Path)
    try {
      $zip.Password = $password
      Assert-True ($zip.Count -eq 4 -and $zip.GetEntry('trial-1/events.csv')) 'Lost trial paths in the encrypted archive.'
      foreach ($entry in $zip) { Assert-True ($entry.AESKeySize -eq 256) 'Published an unencrypted entry.' }
    } finally { $zip.Close() }
  }
  Write-Host 'PASS immediate archive trial scope, reporting, privacy, and retry'
} finally {
  if ([IO.Directory]::Exists($root)) { Remove-Item -LiteralPath $root -Recurse -Force }
}
