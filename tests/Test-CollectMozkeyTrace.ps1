Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# Load the collection functions without dispatching a command or calling Win32.
$collector = Join-Path $PSScriptRoot '../Collect-MozkeyTrace.ps1'
$tokens = $null
$parseErrors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile($collector, [ref] $tokens, [ref] $parseErrors)
if ($parseErrors) { throw ($parseErrors | Out-String) }
foreach ($definition in $ast.EndBlock.Statements) {
  if ($definition -is [System.Management.Automation.Language.FunctionDefinitionAst]) {
    . ([scriptblock]::Create($definition.Extent.Text))
  }
}

$root = Join-Path ([IO.Path]::GetTempPath()) ([Guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($root)
$utf8 = [Text.UTF8Encoding]::new($false)
$controller = Join-Path $root 'controller.ps1'
$decoder = Join-Path $root 'decoder.exe'
[IO.File]::WriteAllText($decoder, '')
$controllerCalls = Join-Path $root 'controller-calls.txt'
[IO.File]::WriteAllText($controller, @'
param($Command, $Session, $Trace)
Add-Content -LiteralPath $controllerCalls $Command
switch ($Command) {
  'start' {
    [IO.File]::WriteAllText($Trace, 'fixture')
    'start_status=0', 'mozkey_enable=0', 'windows_tsf_enable=5', 'windows_tsf_ui_enable=0'
    exit 0
  }
  'stop' {
    if ($stopCode -eq 0) { 'control_status=0', 'events_lost=3', 'log_buffers_lost=2' }
    else { "control_status=$stopCode" }
    exit $stopCode
  }
  'query' { exit 4201 }
}
'@)

$exported = [Collections.Generic.List[string]]::new()
$failures = [Collections.Generic.List[string]]::new()
$stopCode = 0
$clock = [uint64] 0
function Initialize-NativeQueries {}
function Get-ActiveTime { $script:clock += 600000001; return $script:clock }
function Run-Case($Name, [scriptblock] $Test) {
  try {
    & $Test
    Write-Host "PASS $Name"
  } catch {
    $failures.Add($Name)
    Write-Host "FAIL $Name - $($_.Exception.Message)"
  }
}
function Assert-True($Condition, $Message) {
  if (-not $Condition) { throw $Message }
}
function New-Fixture($Name, $StartLog) {
  $path = Join-Path $root $Name
  [void][IO.Directory]::CreateDirectory($path)
  [IO.File]::WriteAllText((Join-Path $path 'etw-starting.txt'), 'fixture')
  [IO.File]::WriteAllText((Join-Path $path 'events.etl'), 'fixture')
  if ($null -ne $StartLog) {
    [IO.File]::WriteAllText((Join-Path $path 'etw-start.txt'), $StartLog)
  }
  return [pscustomobject]@{ Path = $path; Manifest = @{ Session = 'fixture' } }
}

try {
  # Converter failure must preserve the original artifact and withhold CSV.
  Run-Case 'failed decode never publishes a CSV' {
    $fixture = New-Fixture 'decode-failure' $null
    function Start-Process {
      param($FilePath, $ArgumentList, $WindowStyle, $RedirectStandardOutput,
            $RedirectStandardError, [switch] $PassThru, [switch] $Wait)
      [IO.File]::WriteAllText($RedirectStandardOutput, "utc,pid,timestamp")
      [IO.File]::WriteAllText($RedirectStandardError, "failure")
      return [pscustomobject]@{ ExitCode = 1 }
    }
    Export-Trace $fixture.Path 3>$null
    Assert-True (-not (Test-Path (Join-Path $fixture.Path 'events.csv'))) 'A failed decoder published events.csv.'
    Assert-True (Test-Path (Join-Path $fixture.Path 'events.etl')) 'The raw ETL went missing.'
  }
  function Export-Trace($Path) { $exported.Add($Path) }

  Run-Case 'partial provider enable is visible and keeps the recording' {
    $captureRoot = Join-Path $root 'partial-provider'
    [void][IO.Directory]::CreateDirectory($captureRoot)
    $currentFile = Join-Path $captureRoot 'current.txt'
    $SnapshotsOnly = $false
    $Minutes = 1
    $output = @(Start-Recording 3>&1)
    Assert-True (($output -join ' ') -match 'windows_tsf_enable') 'The failed provider was not reported to the operator.'
    $capture = Get-CurrentCapture
    Assert-True ($exported.Contains($capture.Path)) 'The partially armed session was not exported.'
  }
  Run-Case 'truncated start log still stops and exports the trace' {
    $fixture = New-Fixture 'truncated-start' 'mozkey_enable=0'
    $previous = @(Get-Content $controllerCalls).Count
    Complete-Capture $fixture
    $calls = @(Get-Content $controllerCalls | Select-Object -Skip $previous)
    Assert-True ($calls -contains 'stop') 'No stop was attempted after the incomplete launch.'
    Assert-True ($exported.Contains($fixture.Path)) 'The trace was not exported.'
  }
  Run-Case 'stop with unavailable counters still exports' {
    $fixture = New-Fixture 'stop-more-data' 'start_status=0'
    $stopCode = 234
    Complete-Capture $fixture 3>$null
    Assert-True ($exported.Contains($fixture.Path)) 'STOP ended the session but did not export.'
  }
  Run-Case 'already stopped after interrupted start still exports' {
    $fixture = New-Fixture 'interrupted-start' $null
    $stopCode = 4201
    Complete-Capture $fixture 3>$null
    Assert-True ($exported.Contains($fixture.Path)) 'The existing ETL was not exported.'
  }
  Run-Case 'stop retry preserves the final loss counters' {
    $fixture = New-Fixture 'stop-retry' 'start_status=0'
    $stopCode = 4201
    $stopLog = Join-Path $fixture.Path 'etw-stop.txt'
    [IO.File]::WriteAllLines($stopLog, @('control_status=0', 'events_lost=3', 'log_buffers_lost=2'))
    Complete-Capture $fixture
    Assert-True ((Get-Content $stopLog) -contains 'events_lost=3') 'Retry erased an earlier STOP result.'
  }
  Run-Case 'unconfirmed stop leaves the capture recoverable and exits in error' {
    $fixture = New-Fixture 'stop-denied' 'start_status=0'
    $stopCode = 5
    $failed = $false
    try { Complete-Capture $fixture 3>$null } catch { $failed = $true }
    Assert-True ($failed -and -not (Test-Path (Join-Path $fixture.Path 'complete.txt'))) 'Stop failure was reported as completion.'
    Assert-True (-not $exported.Contains($fixture.Path)) 'Decoded an ETL before recovering STOP.'
  }
  Run-Case 'failed foreground sampling preserves the operation and its UTC time' {
    function Initialize-NativeQueries { throw 'fixture snapshot failure' }
    function Get-ForegroundSnapshot { throw 'fixture snapshot failure' }
    $Action = 'Mark'
    $ObservedAt = '2026-12-02T13:44:30+09:00'
    [void](Write-ForegroundSnapshot $root 'stuck-alt' 'Fails' 0 3>$null)
    $files = @(Get-ChildItem $root -Filter 'marks-*.json')
    Assert-True ($files.Count -eq 1) 'The observation marker was not saved.'
    $file = $files[0]
    $json = Get-Content -LiteralPath $file.FullName -Raw
    $record = $json | ConvertFrom-Json
    Assert-True ($record.OperatorResult -eq 'Fails') 'The operator result was lost.'
    Assert-True ($json -match '"OperationUtc"\s*:\s*"2026-12-02T04:44:30\.0000000\+00:00"') 'The observation offset was not normalized.'
    Assert-True ($null -eq $record.SnapshotUtc -and $record.SnapshotStatus -eq 'Unavailable') 'Sampling failure is not distinguishable.'
  }
  Run-Case 'successful snapshot augments the saved marker' {
    function Get-ForegroundSnapshot {
      return [ordered]@{ SnapshotUtc = '2026-12-02T04:45:00.0000000+00:00'; FocusPresent = $true }
    }
    $Action = 'Snapshot'
    $ObservedAt = ''
    $file = Write-ForegroundSnapshot $root 'standalone' 'Observed' 0
    $record = Get-Content -LiteralPath $file -Raw | ConvertFrom-Json
    Assert-True ($record.SnapshotStatus -eq 'Captured' -and $record.FocusPresent) 'The marker was not updated.'
    Assert-True ($null -eq $record.OperationUtc) 'A missing operation time must stay unknown.'
  }
  if ($failures.Count) { exit 1 }
} finally {
  Remove-Item -LiteralPath $root -Recurse -Force
}
