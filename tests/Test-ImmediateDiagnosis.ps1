Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$utf8 = [Text.UTF8Encoding]::new($false)
. "$PSScriptRoot/Import-TestScriptFunctions.ps1" "$PSScriptRoot/../Collect-MozkeyTrace.ps1" | Out-Null

function Assert-True($Condition, $Message) {
  if (-not $Condition) { throw $Message }
}

function New-State([int] $FocusWindow = 91, [int] $ProcessId = 12, [int] $ThreadId = 34) {
  @{
    Window = 90; FocusWindow = $FocusWindow; ForegroundProcessId = $ProcessId; FocusProcessId = $ProcessId
    FocusThreadId = $ThreadId; ForegroundStableDuringRead = $true; GuiFocusQuerySucceeded = $true
    FocusPresent = $true; CaretPresent = $true; KeyboardLayout = '0x04090409'; GuiMenuActive = $false
    GuiMenuOwnerPresent = $false; IsTaskbar = $false; SecureFocus = $false
  }
}

function Initialize-SnapshotQuery {}
function Initialize-ToggleListener {}
function Get-ActiveTime { return [uint64]($fixture.Milliseconds * [TimeSpan]::TicksPerMillisecond) }
function Start-Sleep([int] $Milliseconds) { $fixture.Milliseconds += $Milliseconds }
function Get-InputState {
  if ($fixture.AwayAt -ge 0 -and $fixture.Milliseconds -ge $fixture.AwayAt -and $fixture.Milliseconds -lt $fixture.AwayAt + 1000) {
    $shell = New-State -ProcessId 120 -ThreadId 340
    $shell.IsTaskbar = $true
    return $shell
  }
  if ($fixture.UnlockAt -ge 0 -and $fixture.Milliseconds -lt $fixture.UnlockAt + $fixture.ReturnDelay) {
    return New-State -FocusWindow 92
  }
  return $fixture.State
}
function Register-ObjectEvent($InputObject, $EventName, $SourceIdentifier) { ++$fixture.Subscriptions }
function Unregister-Event($SourceIdentifier) { --$fixture.Subscriptions }
function Remove-Event($EventIdentifier, $SourceIdentifier, $ErrorAction) {}
function Wait-Event($SourceIdentifier, $Timeout) {
  $reason = $fixture.Notices.Dequeue()
  if ($reason -eq 'SessionUnlock' -and $fixture.SawLock) { $fixture.UnlockAt = $fixture.Milliseconds }
  if ($reason -eq 'SessionLock') { $fixture.SawLock = $true }
  [pscustomobject]@{ EventIdentifier = 1; SourceEventArgs = @{ Reason = $reason }; TimeGenerated = [DateTime]::UtcNow }
}
function Request-InputSnapshot($State, $Phase, $Token) { 'TaskWindowUnavailable' }

function Invoke-Case($Name, $Test) {
  $fixture = @{
    Milliseconds = 0; UnlockAt = -1; ReturnDelay = 0; AwayAt = -1; SawLock = $false; Subscriptions = 0
    Notices = [Collections.Generic.Queue[string]]::new(); Messages = [Collections.Generic.List[object]]::new()
    State = New-State; Cancelled = $false; AnswerCount = 0
  }
  foreach ($notice in 'SessionUnlock','SessionLock','SessionLock','SessionUnlock') { $fixture.Notices.Enqueue($notice) }
  $path = Join-Path ([IO.Path]::GetTempPath()) ('mozkey-immediate-' + [Guid]::NewGuid().ToString('N'))
  [void][IO.Directory]::CreateDirectory($path)
  try {
    & $Test
    Write-Host "PASS: $Name"
  } finally { Remove-Item -LiteralPath $path -Recurse -Force }
}

function Start-TestDiagnosis([string[]] $Operations, [scriptblock] $HandleMessage, [switch] $External) {
  $options = @{
    Operations = $Operations; Keyboard = 'Internal'; Layout = 'Unknown'; Target = 'Internal'
    Encrypt = $false; GuiProcessId = 12; EditWindow = 91
  }
  if ($External) { $options.Target = 'External'; $options.GuiProcessId = 120; $options.EditWindow = 0 }
  Invoke-ImmediateDiagnosis -Path $path -Options $options -IsCancelled { $fixture.Cancelled } -Exchange {
    param($Message)
    $fixture.Messages.Add($Message)
    if ($HandleMessage) {
      $override = & $HandleMessage $Message
      if ($null -ne $override) { return $override }
    }
    switch ($Message.Kind) {
      'Prepare' { return @{ Action = 'Ready' } }
      'Answer' {
        ++$fixture.AnswerCount
        return @{ Action = 'Ready'; Answer = 'Absent' }
      }
      'Retry' { return @{ Action = 'Skip' } }
    }
  }
}

Invoke-Case 'same input before and after lock, with 5-second handoff and a 10-second manual return' {
  $fixture.ReturnDelay = 15000
  $diagnosis = Start-TestDiagnosis @('ObserveX')
  Assert-True ($diagnosis.Trials.Count -eq 2 -and $diagnosis.Trials[0].Status -eq 'Recorded' -and
    $diagnosis.Trials[1].Status -eq 'Recorded' -and !$diagnosis.Trials[0].Locked -and $diagnosis.Trials[1].Locked) 'Missing matched trials.'
  $locked = @(Import-Csv "$path/trial-2/win32.csv")
  Assert-True (($locked.event -join ',') -match '^baseline,session.lock,session.unlock,unlock,target.retry,before,tip.reply,after,tip.reply$') 'Lost ordered lock, unlock, sample or retry.'
  Assert-True (($fixture.Messages.Kind -join ',') -match 'Lock,TargetRetry,Observe,Answer' -and $fixture.Subscriptions -eq 0) 'The worker did not report recovery or release WTS.'
  Assert-True ($fixture.Milliseconds -eq 35000 -and $fixture.AnswerCount -eq 2) 'Observation or return used the wrong deadline.'
}

Invoke-Case 'a different focused control in the same process never substitutes for the locked target' {
  $fixture.ReturnDelay = 15001
  $diagnosis = Start-TestDiagnosis @('ObserveX')
  Assert-True ($diagnosis.Trials[1].Status -eq 'Unavailable' -and $diagnosis.Trials[1].MissingReason -eq 'FocusWindowChanged') 'Accepted unrelated focus.'
  Assert-True ($fixture.AnswerCount -eq 1 -and $fixture.Subscriptions -eq 0) 'Asked for an answer without observing the locked trial.'
  Assert-True (($fixture.Messages.Kind -join ',') -match 'TargetRetry,TargetUnavailable,Retry' -and
    $fixture.Milliseconds -eq 25000) 'Comparison did not stop at the manual-return deadline.'
}

Invoke-Case 'cancellation and skips remain distinct from a completed observation' {
  $diagnosis = Start-TestDiagnosis @('ObserveX','Hover','ClickRight') {
    param($Message)
    if ($Message.Kind -eq 'Prepare') {
      if ($Message.Operation -eq 'ObserveX') { return @{ Action = 'Skip' } }
      return @{ Action = 'Cancel' }
    }
  }
  Assert-True (($diagnosis.Trials.Status -join ',') -eq 'NotAttempted,NotAttempted,Cancelled,NotAttempted,NotAttempted,NotAttempted') 'Skipped or cancelled work was reported as a completed trial.'
  Assert-True ($fixture.AnswerCount -eq 0 -and $fixture.Subscriptions -eq 0) 'A skipped trial performed observation.'
}

Invoke-Case 'closing the parent during the lock wait releases notifications and skips the answer' {
  $diagnosis = Start-TestDiagnosis @('ObserveX') {
    param($Message)
    if ($Message.Kind -eq 'Lock') { $fixture.Cancelled = $true }
  }
  Assert-True ($diagnosis.Trials[1].Status -eq 'Cancelled' -and $fixture.AnswerCount -eq 1 -and $fixture.Subscriptions -eq 0) 'Cancellation left the worker waiting or emitted a speculative result.'
}

Invoke-Case 'taskbar activity stays separate from the input field during button observation' {
  $diagnosis = Start-TestDiagnosis @('Hover') {
    param($Message)
    if ($Message.Kind -eq 'Observe' -and !$Message.Locked) { $fixture.AwayAt = $fixture.Milliseconds + 200 }
    if ($Message.Kind -eq 'Answer') { return @{ Action = 'Ready'; Answer = 'Shown' } }
  }
  $rows = @(Import-Csv "$path/trial-1/win32.csv")
  Assert-True ($diagnosis.Trials[0].Status -eq 'Recorded' -and $diagnosis.Trials[1].Status -eq 'Recorded') 'Taskbar transit interrupted the comparison.'
  Assert-True (($rows.event -join ',') -match 'taskbar.enter,taskbar.exit' -and $rows.pid -notcontains '120') 'Taskbar activity inherited the trial target.'
}

Invoke-Case 'a new external field gets a new baseline and cannot share the prior comparison ID' {
  $diagnosis = Start-TestDiagnosis @('ObserveX') {
    param($Message)
    if ($Message.Kind -eq 'AwaitTarget' -and $Message.Locked) { $fixture.State = New-State -FocusWindow 92 }
  } -External
  Assert-True (($diagnosis.Trials.Status -join ',') -ceq 'Recorded,Unavailable,Recorded,Recorded' -and
    ($diagnosis.Trials.PairId -join ',') -ceq '1,1,3,3') "Wrong pairing: $($diagnosis.Trials | ConvertTo-Json -Compress)"
  Assert-True ($fixture.AnswerCount -eq 3 -and @($fixture.Messages | Where-Object Kind -eq 'Lock').Count -eq 1) 'Locked a mismatched target.'
}

Invoke-Case 'worker transports typed prompts, decodes once and retries only the ZIP' {
  $captureRoot = $path
  $capture = Join-Path $captureRoot 'capture-20261222-120000-12345678123456781234567812345678'
  [void][IO.Directory]::CreateDirectory($capture)
  $calls = [Collections.Generic.List[string]]::new()
  function Invoke-ImmediateDiagnosis($Path, $Options, $Exchange, $IsCancelled) {
    $calls.Add('observe')
    Assert-True ($Path -eq $capture -and $Options.Operations -ceq 'ObserveX' -and !(& $IsCancelled)) 'Invalid worker configuration.'
    & $Exchange @{ Kind = 'Observe'; Operation = 'ObserveX'; Locked = $true; Layout = 'US'; NeedsReply = $false; Reason = $null }
    $answer = & $Exchange @{ Kind = 'Answer'; Operation = 'ObserveX'; Locked = $true; Layout = 'US'; NeedsReply = $true; Reason = $null }
    Assert-True ($answer.Action -ceq 'Ready' -and $answer.Answer -ceq 'Absent') 'Worker consumed an answer for a notification.'
    return [pscustomobject]@{
      Keyboard = 'Internal'; Layout = 'US'; Target = 'Internal'; Encrypt = $false; TraceComplete = $false
      Trials = @(@{ Status = 'Recorded'; Answer = $answer.Answer })
    }
  }
  function Export-Trace($Path) { $calls.Add('decode'); return Join-Path $Path 'events.csv' }
  function Save-ImmediateDiagnosis($Path, [Collections.IDictionary] $Diagnosis, $ReadPassword) {
    Assert-True $Diagnosis.TraceComplete 'Complete trace was marked lost.'
    $calls.Add('save')
    if ($calls.Count -eq 3) { throw 'Disk is full' }
    return @{ Report = @{ traceComplete = $true; trials = @(@{ events = @{ mozkey = 0; windowsTsf = 2; windowsTsfUi = 1 } }) } }
  }
  $inputLines = @($capture, "Internal`tUS`tInternal`t0`t$PID`t91`tObserveX", "Ready`tAbsent`t", "Stopped`t0", 'Retry')
  $reader = [IO.StringReader]::new(($inputLines -join "`n"))
  $writer = [IO.StringWriter]::new()
  Invoke-ImmediateWorker $reader $writer
  $messages = $writer.ToString().TrimEnd("`r", "`n") -split '\r?\n'
  Assert-True (($messages -join '|') -ceq "msg`tObserve`tObserveX`t1`tUS`t0`t|msg`tAnswer`tObserveX`t1`tUS`t1`t|stop|saveFailed|saved`t1`t0`t2`t1`tNotReproduced") 'Unexpected worker wire messages.'
  Assert-True (($calls -join ',') -ceq 'observe,decode,save,save') 'Retried observation or ETW instead of saving.'
}

Invoke-Case 'reproduction depends on recorded operator answers, including unknown and skipped trials' {
  $no = @{ Status = 'Recorded'; Answer = 'Hiragana' }
  $yes = @{ Status = 'Recorded'; Answer = 'Appeared' }
  $unknown = @{ Status = 'Recorded'; Answer = 'Other' }
  $skipped = @{ Status = 'NotAttempted' }
  Assert-True ((Get-ImmediateReproduction @($no, $yes, $skipped)) -ceq 'Reproduced') 'A recorded observation was missed.'
  Assert-True ((Get-ImmediateReproduction @($no, $unknown)) -ceq 'Unknown') 'Unrecognized evidence was treated as normal.'
  Assert-True ((Get-ImmediateReproduction @($no, $skipped)) -ceq 'Unknown') 'Skipped evidence was treated as normal.'
}
