param([string] $CollectorRoot = (Join-Path $PSScriptRoot '..'))

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if (-not $IsLinux) { throw 'This test uses a Linux Win32 shim and requires cc.' }

function Assert-True($Condition, $Message) {
  if (-not $Condition) { throw $Message }
}

function Start-Process {
  param($FilePath, $ArgumentList, $WindowStyle, $RedirectStandardOutput,
    $RedirectStandardError, [switch] $PassThru, [switch] $Wait)

  # The launcher and decoder still run as real processes. Linux lacks WindowStyle.
  [void] $PSBoundParameters.Remove('WindowStyle')
  Microsoft.PowerShell.Management\Start-Process @PSBoundParameters
}

$root = Join-Path ([IO.Path]::GetTempPath()) ([Guid]::NewGuid().ToString('N'))
$stagedInterop = Join-Path $root 'interop'
[void] [IO.Directory]::CreateDirectory($stagedInterop)
$fixtures = Join-Path $PSScriptRoot 'fixtures'
$failed = 0

try {
  $shim = Join-Path $root 'win32.so'
  & cc -std=c11 -shared -fPIC -pthread (Join-Path $fixtures 'Fake-MozkeyWin32.c') -o $shim
  if ($LASTEXITCODE -ne 0) { throw 'Could not compile the Win32 fixture.' }

  Add-Type -TypeDefinition @'
using System;
using System.Reflection;
using System.Runtime.InteropServices;

public static class MozkeyShutdownProbe
{
    public static void Load(string path, Assembly hotkeys, Assembly snapshot)
    {
        IntPtr library = NativeLibrary.Load(path);
        DllImportResolver resolve = (name, assembly, flags) => library;
        NativeLibrary.SetDllImportResolver(hotkeys, resolve);
        NativeLibrary.SetDllImportResolver(snapshot, resolve);
        NativeLibrary.SetDllImportResolver(typeof(MozkeyShutdownProbe).Assembly, resolve);
    }

    [DllImport("win32-fixture")] public static extern void Configure(int mode);
    [DllImport("win32-fixture")] public static extern uint Registrations();
    [DllImport("win32-fixture")] public static extern int PostCalls();
    [DllImport("win32-fixture")] public static extern int UnregisterCalls();
    [DllImport("win32-fixture")] public static extern void ResumeWorker();
}
'@

  $sourceInterop = Join-Path $CollectorRoot 'interop'
  foreach ($file in 'Mozkey472FocusSafeKeys.cs', 'Mozkey472Snapshot.cs') {
    Copy-Item -LiteralPath (Join-Path $sourceInterop $file) -Destination $stagedInterop
    Add-Type -LiteralPath (Join-Path $stagedInterop $file)
  }
  [MozkeyShutdownProbe]::Load($shim, [Mozkey472FocusSafeKeys].Assembly, [Mozkey472Snapshot].Assembly)

  $cases = @(
    @{ Name = 'normal stop'; Mode = 0; Warning = ''; Parked = $false }
    @{ Name = 'post rejected with worker idle'; Mode = 1; Warning = 'Windows エラー 1816'; Parked = $true }
    @{ Name = 'post accepted with worker stalled'; Mode = 2; Warning = '1秒以内'; Parked = $true }
    @{ Name = 'one unregister call rejected'; Mode = 3; Warning = '解除.*Windows エラー 5'; Parked = $false }
    @{ Name = 'post and ETW stop both rejected'; Mode = 4; Warning = 'Windows エラー 1816'; Parked = $true }
  )

  $f9 = 1 -shl 9
  $watchKeys = $f9 -bor (1 -shl 11)
  foreach ($case in $cases) {
    $bundle = Join-Path $root ('case-' + $case.Mode)
    [void] [IO.Directory]::CreateDirectory($bundle)
    $collector = Join-Path $bundle 'Collect-MozkeyTrace.ps1'
    Copy-Item -LiteralPath (Join-Path $CollectorRoot 'Collect-MozkeyTrace.ps1') -Destination $collector
    Copy-Item -LiteralPath $stagedInterop -Destination $bundle -Recurse
    foreach ($file in 'MozkeyTraceControl.exe', 'Decode-MozkeyTrace.exe') {
      $path = Join-Path $bundle $file
      Copy-Item -LiteralPath (Join-Path $fixtures 'Fake-MozkeyTraceTools.sh') -Destination $path
      & chmod +x $path
      if ($LASTEXITCODE -ne 0) { throw "Could not make $file executable." }
    }
    $rejectEtw = Join-Path $bundle 'reject-etw-stop'
    $etwRejected = $case.Mode -eq 4
    if ($etwRejected) { [IO.File]::WriteAllText($rejectEtw, '') }

    [MozkeyShutdownProbe]::Configure($case.Mode)
    $output = [Collections.Generic.List[object]]::new()
    $failure = $null
    try {
      try {
        & $collector -Action Watch 3>&1 6>$null | ForEach-Object { $output.Add($_) }
      } catch {
        $failure = $_.Exception
      }

      $captures = Join-Path $bundle 'captures'
      $capture = Join-Path $captures ([IO.File]::ReadAllText((Join-Path $captures 'current.txt')).Trim())
      $marks = @(Get-ChildItem -LiteralPath $capture -Filter 'marks-*.json')
      Assert-True ($marks.Count -eq 1) 'One F9 press must save exactly one observation.'
      $mark = [IO.File]::ReadAllText($marks[0].FullName) | ConvertFrom-Json
      Assert-True ($mark.Step -eq 'symptom-observed' -and $mark.OperatorResult -eq 'Observed') 'The symptom observation was lost.'
      Assert-True ($mark.SnapshotStatus -eq 'Captured' -and $mark.FocusPresent) 'The foreground snapshot was lost.'
      Assert-True ([IO.File]::Exists((Join-Path $capture 'events.etl'))) 'The raw ETW trace was lost.'
      $lock = [IO.File]::Open((Join-Path $captures 'record.lock'), 'Open', 'Write', 'None')
      $lock.Dispose()

      $complete = Join-Path $capture 'complete.txt'
      $csv = Join-Path $capture 'events.csv'
      if ($etwRejected) {
        Assert-True ($failure -and $failure.Message -like '*ETW を停止できませんでした*') 'Watch did not report the ETW stop failure.'
        Assert-True (-not [IO.File]::Exists($complete) -and -not [IO.File]::Exists($csv)) 'Watch completed an unstopped trace.'
        Assert-True ([IO.File]::ReadAllText((Join-Path $capture 'etw-stop.txt')) -match 'control_status=5') 'The failed stop result was lost.'
      } else {
        if ($failure) { throw "Watch failed after saving the observation: $($failure.Message)" }
        Assert-True ($output.Contains($capture)) 'Watch did not return the saved capture path.'
      }

      Assert-True ([MozkeyShutdownProbe]::PostCalls() -eq 1) 'Dispose did not post exactly one stop message.'
      $warning = @($output | Where-Object { $_ -is [Management.Automation.WarningRecord] } | ForEach-Object Message) -join ' '
      if ($case.Warning) {
        Assert-True ($warning -match $case.Warning) "The expected shutdown warning was missing: $warning"
      } else {
        Assert-True (-not $warning) "Unexpected shutdown warning: $warning"
      }

      if ($case.Parked) {
        Assert-True ([MozkeyShutdownProbe]::Registrations() -eq $watchKeys) 'Watch returned after the fixture unblocked the worker.'
        [MozkeyShutdownProbe]::ResumeWorker()
        $released = [Threading.SpinWait]::SpinUntil([Func[bool]] { [MozkeyShutdownProbe]::Registrations() -eq 0 }, 1000)
        Assert-True $released 'The registered hotkeys remained after the worker resumed.'
      } elseif ($case.Mode -eq 3) {
        Assert-True ([MozkeyShutdownProbe]::Registrations() -eq $f9) 'The fixture must reject F9 unregistration and release F11.'
      } else {
        Assert-True ([MozkeyShutdownProbe]::Registrations() -eq 0) 'The worker left its hotkeys registered.'
      }
      Assert-True ([MozkeyShutdownProbe]::UnregisterCalls() -eq 2) 'The owner did not attempt to release both hotkeys.'

      if ($etwRejected) {
        Remove-Item -LiteralPath $rejectEtw
        Assert-True ((& $collector -Action Stop) -eq $capture) 'The capture could not be finished with Stop.'
      }
      Assert-True ([IO.File]::Exists($complete)) 'The capture has no completion marker.'
      $events = @(Import-Csv -LiteralPath $csv)
      $converted = $events.Count -eq 1 -and $events[0].event -eq 'fixture' -and $events[0].jst -like '*+09:00'
      Assert-True $converted 'ETW was not converted and published after stopping.'
      Write-Information -InformationAction Continue "PASS $($case.Name)"
    } catch {
      ++$failed
      Write-Information -InformationAction Continue "FAIL $($case.Name) - $($_.Exception.Message)"
    } finally {
      if ([MozkeyShutdownProbe]::UnregisterCalls() -lt 2) {
        [MozkeyShutdownProbe]::ResumeWorker()
        [void] [Threading.SpinWait]::SpinUntil([Func[bool]] { [MozkeyShutdownProbe]::UnregisterCalls() -eq 2 }, 6000)
      }
    }
  }
} finally {
  Remove-Item -LiteralPath $root -Recurse -Force
}

if ($failed) { exit 1 }
