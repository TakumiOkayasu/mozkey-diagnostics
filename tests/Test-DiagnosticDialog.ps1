$ErrorActionPreference = 'Stop'
$exe = Get-Item -LiteralPath (Join-Path $PSScriptRoot '../MozkeyDiagnostics.exe')
$folder = Join-Path ([IO.Path]::GetTempPath()) ("Mozkey GUI " + [guid]::NewGuid())
$worker = $null

function Read-Worker($Worker) {
  $line = $Worker.StandardOutput.ReadLineAsync().WaitAsync([TimeSpan]::FromSeconds(25)).GetAwaiter().GetResult()
  if ($null -eq $line) { throw 'The packaged diagnostic worker exited before replying.' }
  return $line
}

try {
  [void][IO.Directory]::CreateDirectory($folder)
  $standalone = Join-Path $folder $exe.Name
  Copy-Item -LiteralPath $exe.FullName -Destination $standalone
  $process = Start-Process -FilePath $standalone -ArgumentList '--dialog-self-test' -WindowStyle Hidden -Wait -PassThru
  if ($process.ExitCode -ne 0) { throw 'The standalone diagnostic settings dialog did not initialize.' }
  if (Test-Path -LiteralPath (Join-Path $folder 'captures')) { throw 'Initializing the dialog started recording.' }
  if (Get-ChildItem -LiteralPath $folder -Force | Where-Object FullName -ne $standalone) {
    throw 'Initializing the dialog wrote an additional file.'
  }
  Write-Host 'PASS standalone dialog starts idle without PowerShell or ETW'

  # Follow the real embedded worker protocol without activating a window or
  # requesting elevation. A skipped trial still saves its structured status.
  $capture = Join-Path $folder "captures/capture-20261222-123456-$([Guid]::NewGuid().ToString('N'))"
  [void][IO.Directory]::CreateDirectory($capture)
  $start = [Diagnostics.ProcessStartInfo]::new((Join-Path $PSHOME 'pwsh.exe'))
  $start.UseShellExecute = $false
  $start.CreateNoWindow = $true
  $start.RedirectStandardInput = $true
  $start.RedirectStandardOutput = $true
  $start.StandardInputEncoding = [Text.UTF8Encoding]::new($false)
  $start.StandardOutputEncoding = $start.StandardInputEncoding
  $bootstrap = @'
$ErrorActionPreference = 'Stop'
$binary = $args[0]
$package = & $binary --package | ConvertFrom-Json
$immediateWorker = $true
& ([scriptblock]::Create($package.Collector))
'@
  foreach ($argument in '-NoLogo', '-NoProfile', '-NonInteractive', '-CommandWithArgs', $bootstrap, $standalone) {
    $start.ArgumentList.Add($argument)
  }
  $worker = [Diagnostics.Process]::Start($start)
  $worker.StandardInput.WriteLine($capture)
  $worker.StandardInput.WriteLine(@('Unknown', 'Unknown', 'External', '0', $PID, '0', 'ObserveX') -join "`t")
  if ((Read-Worker $worker) -cne "msg`tPrepare`tObserveX`t0`tUnknown`t1`t") { throw 'The worker did not prompt for a trial.' }
  $worker.StandardInput.WriteLine('Skip')
  if ((Read-Worker $worker) -cne 'stop') { throw 'The worker did not request ETW shutdown.' }
  $worker.StandardInput.WriteLine("Stopped`t1")
  if ((Read-Worker $worker) -cne "saved`t0`t?`t?`t?`tUnknown") { throw 'The worker did not save the incomplete result.' }
  $worker.StandardInput.Close()
  if (!$worker.WaitForExit(5000) -or $worker.ExitCode -ne 0) { throw 'The packaged worker did not exit cleanly.' }

  $archive = [IO.Compression.ZipFile]::OpenRead((Join-Path $capture 'diagnostics.zip'))
  try {
    if ($archive.Count -ne 1 -or $archive.Entries[0].FullName -cne 'capture.json') { throw 'The skipped trial shared unrelated data.' }
    $reader = [IO.StreamReader]::new($archive.Entries[0].Open())
    try { $report = $reader.ReadToEnd() | ConvertFrom-Json } finally { $reader.Dispose() }
    $unexpected = @($report.trials | Where-Object status -CNE 'NotAttempted')
    if ($report.traceComplete -or $report.trials.Count -ne 2 -or $unexpected.Count) {
      throw 'The ZIP did not distinguish skipped work from a completed observation.'
    }
  } finally { $archive.Dispose() }
  Write-Host 'PASS embedded worker saves the ZIP from a structured simulated interaction'
} finally {
  if ($worker) {
    if (!$worker.HasExited) { $worker.Kill(); [void]$worker.WaitForExit(5000) }
    $worker.Dispose()
  }
  if ([IO.Directory]::Exists($folder)) { [IO.Directory]::Delete($folder, $true) }
}
