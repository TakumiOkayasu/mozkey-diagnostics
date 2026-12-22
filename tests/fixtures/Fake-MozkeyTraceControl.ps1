param(
  [ValidateSet('start', 'stop')]
  [string] $Command,
  [string] $Session,
  [string] $Trace
)

# The test invokes this in the same PowerShell session and supplies its state.
if (-not $Session) { throw 'The collector did not supply an ETW session name.' }
$fakeControllerCalls.Add($Command)

switch ($Command) {
  'start' {
    if ($fakeStartCode -ne 0) {
      "start_status=$fakeStartCode"
      exit $fakeStartCode
    }
    [IO.File]::WriteAllText($Trace, 'fixture')
    if ($null -ne $fakeStartOutput) {
      $fakeStartOutput
    } else {
      'start_status=0', "mozkey_enable=$fakeMozkeyEnableCode", 'windows_tsf_enable=0', 'windows_tsf_ui_enable=0'
    }
    exit 0
  }
  'stop' {
    if ($null -ne (Get-Variable -Name fakeStopOutput -ValueOnly -ErrorAction Ignore)) {
      $fakeStopOutput
      exit $fakeStopCode
    }
    "control_status=$fakeStopCode"
    if ($fakeStopCode -eq 0) {
      'events_lost=3', 'log_buffers_lost=2'
    }
    exit $fakeStopCode
  }
}
