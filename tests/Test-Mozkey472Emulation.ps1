Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$scriptPath = Join-Path $PSScriptRoot '..\Invoke-Mozkey472Emulation.ps1'
[void](. (Join-Path $PSScriptRoot 'Import-TestScriptFunctions.ps1') $scriptPath)

function Assert-Equal($Expected, $Actual) {
  if ($Expected -ne $Actual) { throw "期待値 $Expected、実際の値 $Actual" }
}

$measurements = @{
  'focused-key' = @{ ImeOpened = 1 }
  'focused-left' = @{ ImeOpened = 1 }
  'restored-combined' = @{ KeyOpened = 0; LeftOpened = 0; TooltipPresent = 1; MenuApiReached = 1; MenuOwnerExpected = 1; MenuItems = 13 }
}
Assert-Equal 'Matched' (Get-EmulationOutcome $measurements)
$measurements['restored-combined'].KeyOpened = 1
Assert-Equal 'Different' (Get-EmulationOutcome $measurements)
$measurements['restored-combined'].KeyOpened = 0
$measurements['restored-combined'].MenuApiReached = 0
Assert-Equal 'Different' (Get-EmulationOutcome $measurements)
$measurements['focused-key'].ImeOpened = 0
Assert-Equal 'BaselineFailed' (Get-EmulationOutcome $measurements)
$measurements.Remove('restored-combined')
Assert-Equal 'Incomplete' (Get-EmulationOutcome $measurements)
$measurements['focused-key'].ImeOpened = 1

$measurements['restored-key'] = @{ ImeOpened = 1 }
$measurements['restored-left'] = @{ ImeOpened = 1 }
$measurements['restored-right'] = @{ TooltipPresent = 1; MenuApiReached = 1; MenuOwnerExpected = 1; MenuItems = 13 }
Assert-Equal 'Matched' (Get-EmulationOutcome $measurements -ExpectFixed)
$measurements['restored-left'].ImeOpened = 0
Assert-Equal 'Different' (Get-EmulationOutcome $measurements -ExpectFixed)

$lines = @('ImeOpened=0', 'ForegroundUnchanged=1', 'ThreadFocusUnchanged=1')
Assert-Equal 0 (Read-ProbeResult $lines 'key').ImeOpened
Assert-Equal $null (Read-ProbeResult @('ForegroundUnchanged=1', 'ThreadFocusUnchanged=1') 'key')
Assert-Equal $null (Read-ProbeResult ($lines + 'ImeOpened=0') 'key')
Assert-Equal $null (Read-ProbeResult ($lines -replace 'ForegroundUnchanged=1', 'ForegroundUnchanged=0') 'key')
Assert-Equal $null (Read-ProbeResult ($lines -replace 'ImeOpened=0', 'ImeOpened=-1') 'key')

Write-Information -InformationAction Continue '隔離テストの結果判定とログ読取のテストが通りました。'
