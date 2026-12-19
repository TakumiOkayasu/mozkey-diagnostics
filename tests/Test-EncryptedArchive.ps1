#Requires -Version 7.5
param([string] $Binary = './MozkeyDiagnostics.exe')
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$package = & $Binary --package | ConvertFrom-Json
$collector = [scriptblock]::Create($package.Collector)
$testDir = Join-Path ([IO.Path]::GetTempPath()) ('診断 ' + [guid]::NewGuid())
$null = New-Item -ItemType Directory -Path $testDir
$binary = Join-Path $testDir 'MozkeyDiagnostics.exe'
$secret = [guid]::NewGuid().ToString('N')
function Read-Host([string] $Prompt, [switch] $AsSecureString) {
  if (!$AsSecureString) { throw 'Prompt did not mask the password.' }
  ConvertTo-SecureString $secret -AsPlainText -Force
}
try {
  $source = Join-Path $testDir 'diagnostics.zip'
  $zip = [IO.Compression.ZipFile]::Open($source, 'Create')
  try {
    $writer = [IO.StreamWriter]::new($zip.CreateEntry('report.json').Open())
    try { $writer.Write('synthetic payload') } finally { $writer.Dispose() }
  } finally { $zip.Dispose() }
  $original = (Get-FileHash $source).Hash
  $path = & $collector -ProtectZip $source
  if ((Get-FileHash $source).Hash -ne $original) { throw 'Changed the original.' }
  $archive = [ICSharpCode.SharpZipLib.Zip.ZipFile]::new($path)
  try {
    $archive.Password = [guid]::NewGuid().ToString('N')
    $rejected = $false
    try {
      $stream = $archive.GetInputStream($archive.GetEntry('diagnostics.zip'))
      try { $stream.CopyTo([IO.Stream]::Null) } finally { $stream.Dispose() }
    } catch { $rejected = $true }
    if (!$rejected) { throw 'Incorrect password accepted.' }
  } finally { $archive.Close() }
  $archive = [ICSharpCode.SharpZipLib.Zip.ZipFile]::new($path)
  try {
    $entry = $archive.GetEntry('diagnostics.zip')
    if ($archive.Count -ne 1 -or $entry.AESKeySize -ne 256 -or $entry.Name -ne 'diagnostics.zip') { throw 'Expected an AES-256 envelope.' }
    $archive.Password = $secret
    $stream = $archive.GetInputStream($entry)
    try { if ((Get-FileHash -InputStream $stream).Hash -ne $original) { throw 'Contents changed.' } }
    finally { $stream.Dispose() }
  } finally { $archive.Close() }
  $blocked = $false
  try { & $collector -ProtectZip $source } catch { $blocked = $true }
  if (!$blocked) { throw 'Overwrote the previous encrypted archive.' }
  $folder = Join-Path $testDir 'record'
  $null = New-Item -ItemType Directory -Path $folder
  [IO.File]::WriteAllText("$folder/capture.json", '{"Bundle":true,"Encrypt":true}')
  [IO.File]::WriteAllText("$folder/complete.txt", 'done')
  $captureRoot = $testDir
  $currentFile = Join-Path $testDir 'current.txt'
  $utf8 = [Text.UTF8Encoding]::new($false)
  foreach ($definition in $collector.Ast.EndBlock.Statements) {
    if ($definition -is [Management.Automation.Language.FunctionDefinitionAst]) {
      . ([scriptblock]::Create($definition.Extent.Text))
    }
  }
  Compress-Capture $folder -Encrypt
  $file = Join-Path $folder 'diagnostics.zip'
  $archive = [ICSharpCode.SharpZipLib.Zip.ZipFile]::new($file)
  try {
    if (!$archive.GetEntry('capture.json') -or !$archive.GetEntry('complete.txt')) { throw 'Incomplete archive.' }
    foreach ($item in $archive) { if ($item.AESKeySize -ne 256) { throw 'Unencrypted entry.' } }
  } finally { $archive.Close() }
  if ([Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes($file)).Contains($secret)) { throw 'Password in output.' }
  Write-Host 'PASS encrypted capture and protected resident ZIP'
} finally {
  Remove-Item -LiteralPath $testDir -Force -Recurse
}
