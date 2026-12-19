#Requires -Version 7.4
param([Parameter(Mandatory)][string] $Installer, [Parameter(Mandatory)][string] $Destination, [switch] $FocusRecovery)
$ErrorActionPreference = 'Stop'
$source = (Get-Item -LiteralPath $Installer).FullName
# Read the MSI database in place. Never install it or run custom actions on the runner.
$engine = New-Object -ComObject WindowsInstaller.Installer
$db = $engine.OpenDatabase($source, 0)
$view = $db.OpenView('SELECT `FileSize` FROM `File` WHERE `File` = ''mozc_tip64.dll''')
$view.Execute()
$row = $view.Fetch()
if (!$row -or $row.IntegerData(1) -le 0) { throw 'Missing x64 TIP in MSI.' }
$view.Close()

$null = New-Item -ItemType Directory -Path $Destination
$name = if ($FocusRecovery) { 'Mozkey-diagnostic-v1.4.0-545-x64.msi' } else { 'Mozkey-diagnostic-v1.4.0-x64.msi' }
$package = Join-Path $Destination $name
[IO.File]::Copy($source, $package)
$digest = (Get-FileHash -LiteralPath $package -Algorithm SHA256).Hash.ToLowerInvariant()
"$digest  $name" | Set-Content -LiteralPath (Join-Path $Destination 'SHA256SUMS') -Encoding ascii
